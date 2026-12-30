package main

import (
	"encoding/binary"
	"errors"
	"net"
	"net/netip"
	"runtime"
	"sync"
	"syscall"
	"time"

	"golang.org/x/net/ipv4"
)

// Two ways to do the work of many system calls in one, both only on Linux.

const batchSize = 64

// back is the games' side with -batch: a few sockets for everybody instead of
// one a player. A player is known by the address they write from and by the
// socket; a person's second game goes through the second socket.
type back struct {
	mu     sync.RWMutex
	places map[place]*session
	socks  []*net.UDPConn
	closed bool
}

type place struct {
	sock int
	from netip.Addr     // ours, one a person
	game netip.AddrPort // the socket hears all of this machine: only the games count
}

func newBack(h *hub) (*back, error) {
	b := &back{places: map[place]*session{}}
	for i := range h.each {
		c, err := net.ListenUDP("udp4", nil)
		if err != nil {
			return nil, err
		}
		c.SetReadBuffer(1 << 20)
		p := ipv4.NewPacketConn(c)
		if err := p.SetControlMessage(ipv4.FlagDst, true); err != nil {
			return nil, err
		}
		b.socks = append(b.socks, c)
		go b.read(i, p)
	}
	go b.watch(h)
	return b, nil
}

func (b *back) read(sock int, c *ipv4.PacketConn) {
	ms := make([]ipv4.Message, batchSize)
	for i := range ms {
		ms[i].Buffers = [][]byte{make([]byte, 4096)}
		ms[i].OOB = make([]byte, 64)
	}
	for {
		n, err := c.ReadBatch(ms, 0)
		if err != nil {
			if errors.Is(err, net.ErrClosed) {
				return
			}
			continue
		}
		now := time.Now()
		b.mu.RLock()
		for i := range ms[:n] {
			m := &ms[i]
			from, ok := m.Addr.(*net.UDPAddr)
			to, ok2 := destination(m.OOB[:m.NN])
			if !ok || !ok2 {
				continue
			}
			at := from.AddrPort()
			s := b.places[place{sock, to, netip.AddrPortFrom(at.Addr().Unmap(), at.Port())}]
			if s != nil {
				s.heard.Store(now.UnixNano())
				s.fromGamePacket(append([]byte(nil), m.Buffers[0][:m.N]...), now)
			}
		}
		b.mu.RUnlock()
	}
}

// destination finds the address a packet was sent to in the kernel's notes on it.
func destination(oob []byte) (netip.Addr, bool) {
	for len(oob) >= syscall.SizeofCmsghdr {
		n := int(binary.NativeEndian.Uint64(oob)) // cmsg_len
		level, kind := binary.NativeEndian.Uint32(oob[8:]), binary.NativeEndian.Uint32(oob[12:])
		if n < syscall.SizeofCmsghdr || n > len(oob) {
			break
		}
		if level == syscall.IPPROTO_IP && kind == syscall.IP_PKTINFO && n >= syscall.SizeofCmsghdr+12 {
			return netip.AddrFrom4([4]byte(oob[syscall.SizeofCmsghdr+8:])), true
		}
		oob = oob[min(len(oob), (n+7)&^7):]
	}
	return netip.Addr{}, false
}

// backPlace is one player's hold on the shared sockets.
type backPlace struct {
	b    *back
	at   place
	info []byte // tells the kernel which address to write from
}

func (b *back) open(s *session, from netip.Addr, game netip.AddrPort) (gameConn, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	for i := range b.socks {
		at := place{i, from, netip.AddrPortFrom(game.Addr().Unmap(), game.Port())}
		if b.places[at] == nil {
			b.places[at] = s
			s.heard.Store(time.Now().UnixNano())
			return &backPlace{b, at, (&ipv4.ControlMessage{Src: from.AsSlice()}).Marshal()}, nil
		}
	}
	return nil, errFull
}

func (p *backPlace) Write(b []byte) (int, error) {
	n, _, err := p.b.socks[p.at.sock].WriteMsgUDPAddrPort(b, p.info, p.at.game)
	return n, err
}

func (p *backPlace) Close() error {
	p.b.mu.Lock()
	defer p.b.mu.Unlock()
	delete(p.b.places, p.at)
	return nil
}

// watch notices a game server that has gone. A socket for many hears nothing
// of that, so a silent game is asked over a socket of its own.
func (b *back) watch(h *hub) {
	for range time.Tick(time.Second) {
		silent := map[netip.AddrPort][]*session{}
		b.mu.RLock()
		for at, s := range b.places {
			if time.Since(time.Unix(0, s.heard.Load())) > goneAfter {
				silent[at.game] = append(silent[at.game], s)
			}
		}
		b.mu.RUnlock()
		for game, all := range silent {
			if refuses(game) {
				for _, s := range all {
					s.endWith(refused, errGone.Error())
				}
			}
		}
	}
}

func refuses(game netip.AddrPort) bool {
	c, err := net.DialUDP("udp4", nil, net.UDPAddrFromAddrPort(game))
	if err != nil {
		return false
	}
	defer c.Close()
	c.Write([]byte("\xff\xff\xff\xffping"))
	c.SetReadDeadline(time.Now().Add(200 * time.Millisecond))
	_, err = c.Read(make([]byte, 64))
	return errors.Is(err, syscall.ECONNREFUSED)
}

// batchedConn is the browsers' QUIC socket with -batch: what many players'
// connections write at about the same time goes out in one call. (quic-go
// reads in batches already.)
type batchedConn struct {
	*net.UDPConn
	p     *ipv4.PacketConn
	mu    sync.Mutex
	queue []ipv4.Message
	free  []ipv4.Message
	wake  chan struct{}
}

func newBatchedConn(c *net.UDPConn) net.PacketConn {
	b := &batchedConn{UDPConn: c, p: ipv4.NewPacketConn(c), wake: make(chan struct{}, 1)}
	go b.run()
	return b
}

func (b *batchedConn) WriteMsgUDP(p, oob []byte, to *net.UDPAddr) (int, int, error) {
	b.mu.Lock()
	var m ipv4.Message
	if n := len(b.free); n > 0 {
		m, b.free = b.free[n-1], b.free[:n-1]
	} else {
		m.Buffers = [][]byte{nil}
	}
	m.Buffers[0] = append(m.Buffers[0][:0], p...)
	m.OOB = append(m.OOB[:0], oob...)
	m.Addr = to
	b.queue = append(b.queue, m)
	b.mu.Unlock()
	select {
	case b.wake <- struct{}{}:
	default:
	}
	return len(p), len(oob), nil
}

func (b *batchedConn) run() {
	var ms []ipv4.Message
	for range b.wake {
		// behind the other players' goroutines that are ready now
		runtime.Gosched()
		b.mu.Lock()
		ms, b.queue = b.queue, ms[:0]
		b.mu.Unlock()
		for rest := ms; len(rest) > 0; {
			n, err := b.p.WriteBatch(rest[:min(len(rest), 1024)], 0)
			if err != nil {
				if errors.Is(err, net.ErrClosed) {
					return
				}
				// too large while quic-go looks for the path's size, or this one's address
				n = max(n, 0) + 1
			}
			rest = rest[min(n, len(rest)):]
		}
		b.mu.Lock()
		b.free = append(b.free, ms...)
		b.mu.Unlock()
	}
}
