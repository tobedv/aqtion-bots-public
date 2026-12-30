package main

import (
	"context"
	"crypto/tls"
	"errors"
	"log"
	"net"
	"net/http"
	"net/netip"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/quic-go/quic-go"
	"github.com/quic-go/quic-go/http3"
	"github.com/quic-go/webtransport-go"
)

// The door for WebTransport, a UDP port open to everybody. An address that
// has not shown it is real gets one short Retry packet, always smaller than
// what it sent. After that it may open a few connections a minute.

const (
	knocks     = 20 // new connections a minute from one address
	knocksAll  = 600
	doorMemory = 20000 // addresses remembered at once
)

var errKnocks = errors.New("too many connections")

type door struct {
	mu    sync.Mutex
	since time.Time
	by    map[netip.Prefix]int
	all   int
}

// person is what counts as one address: a home has a whole IPv6 /64.
func person(a netip.Addr) netip.Prefix {
	a = a.Unmap()
	bits := 32
	if a.Is6() {
		bits = 64
	}
	p, _ := a.WithZone("").Prefix(bits)
	return p
}

func (d *door) open(a netip.Addr, now time.Time) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if now.Sub(d.since) > time.Minute {
		d.since, d.by, d.all = now, map[netip.Prefix]int{}, 0
	}
	p := person(a)
	if d.all >= knocksAll || d.by[p] >= knocks || (d.by[p] == 0 && len(d.by) >= doorMemory) {
		return errKnocks
	}
	d.all++
	d.by[p]++
	return nil
}

func (h *hub) webTransport(config *tls.Config, lossy *lossyConn) *webtransport.Server {
	mux := http.NewServeMux()
	wt := &webtransport.Server{
		H3: &http3.Server{
			TLSConfig:      http3.ConfigureTLSConfig(config),
			Handler:        mux,
			MaxHeaderBytes: 8 << 10,
			QUICConfig: &quic.Config{
				EnableDatagrams:                  true,
				EnableStreamResetPartialDelivery: true,
				RequireStreamCreditRelease:       true,
				HandshakeIdleTimeout:             5 * time.Second,
				MaxIdleTimeout:                   15 * time.Second,
				KeepAlivePeriod:                  5 * time.Second,
				MaxIncomingStreams:               4,
				// a player sends datagrams, hardly anything else
				MaxStreamReceiveWindow:     64 << 10,
				MaxConnectionReceiveWindow: 128 << 10,
			},
		},
		CheckOrigin: h.originOK,
	}
	mux.HandleFunc("/aq-relay", h.serveWebTransport(wt, lossy))
	// a browser that thinks the site itself is here goes back to TCP with this
	mux.HandleFunc("/", func(w http.ResponseWriter, _ *http.Request) { w.WriteHeader(http.StatusMisdirectedRequest) })
	return wt
}

func (h *hub) serveQUIC(wt *webtransport.Server, pc net.PacketConn) error {
	tr := &quic.Transport{
		Conn:                pc,
		VerifySourceAddress: func(net.Addr) bool { return true },
		ConnContext: func(ctx context.Context, c *quic.ClientInfo) (context.Context, error) {
			a, err := netip.ParseAddrPort(c.RemoteAddr.String())
			if err != nil || !c.AddrVerified {
				return ctx, errKnocks
			}
			if err := h.door.open(a.Addr(), time.Now()); err != nil {
				h.m.refused.Add(1)
				return ctx, err
			}
			return ctx, nil
		},
	}
	ln, err := tr.ListenEarly(wt.H3.TLSConfig, wt.H3.QUICConfig)
	if err != nil {
		return err
	}
	for {
		c, err := ln.Accept(context.Background())
		if err != nil {
			return err
		}
		go wt.ServeQUICConn(c)
	}
}

// socket is the UDP socket systemd hands over (LISTEN_FDS), so that the relay
// needs no right to a low port, or one of its own.
func socket(addr string) (net.PacketConn, error) {
	if addr != "systemd" {
		return net.ListenPacket("udp", addr)
	}
	if os.Getenv("LISTEN_PID") != strconv.Itoa(os.Getpid()) || os.Getenv("LISTEN_FDS") != "1" {
		return nil, errors.New("systemd gave no socket")
	}
	f := os.NewFile(3, "quic")
	defer f.Close()
	return net.FilePacketConn(f)
}

// certFiles gives the certificate in the two files, and the new one after
// they have changed.
type certFiles struct {
	cert, key string
	name      string // the only server name answered, if set
	mu        sync.Mutex
	pair      *tls.Certificate
	from      time.Time // the file's time
	looked    time.Time
}

func (f *certFiles) get(hello *tls.ClientHelloInfo) (*tls.Certificate, error) {
	if f.name != "" && hello != nil && !strings.EqualFold(hello.ServerName, f.name) {
		return nil, errors.New("another server's name")
	}
	f.mu.Lock()
	defer f.mu.Unlock()
	if f.pair != nil && time.Since(f.looked) < time.Minute {
		return f.pair, nil
	}
	f.looked = time.Now()
	st, err := os.Stat(f.cert)
	if err == nil && (f.pair == nil || !st.ModTime().Equal(f.from)) {
		var pair tls.Certificate
		if pair, err = tls.LoadX509KeyPair(f.cert, f.key); err == nil {
			f.pair, f.from = &pair, st.ModTime()
		}
	}
	if f.pair == nil {
		return nil, err
	}
	if err != nil {
		log.Print("the certificate could not be read again, the old one stays: ", err)
	}
	return f.pair, nil
}
