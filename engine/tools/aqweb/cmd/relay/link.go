package main

import (
	"context"
	"encoding/json"
	"errors"
	"net"
	"net/http"
	"net/netip"
	"net/url"
	"strings"
	"sync"
	"time"

	"github.com/coder/websocket"
	"github.com/quic-go/webtransport-go"
)

// A link carries packets to and from one browser.
type link interface {
	send(p []byte) error
	// receive gives the next packet; the slice is good until the next call
	receive() ([]byte, error)
	control(msg any) error
	// close with a code of refused tells the page not to try again, and why
	close(code int, reason string)
}

const refused = 3

// What a player who leaves sends last, so that the place is not kept for a
// return. Closing codes can get lost with the connection.
var leaving = []byte("leave")

var errLeft = errors.New("left")

type wsLink struct {
	c   *websocket.Conn
	buf [4096]byte
}

func (l *wsLink) send(p []byte) error {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	return l.c.Write(ctx, websocket.MessageBinary, p)
}

func (l *wsLink) receive() ([]byte, error) {
	for {
		kind, r, err := l.c.Reader(context.Background())
		if err != nil {
			return nil, err
		}
		n := 0
		for {
			m, err := r.Read(l.buf[n:])
			n += m
			if err != nil {
				break
			}
			if n == len(l.buf) {
				return nil, errors.New("message too large")
			}
		}
		if kind == websocket.MessageBinary {
			return l.buf[:n], nil
		}
	}
}

func (l *wsLink) control(msg any) error {
	b, _ := json.Marshal(msg)
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	return l.c.Write(ctx, websocket.MessageText, b)
}

// watch ends a line that has gone silent, which TCP alone may not notice for many minutes. The browser answers a ping
// by itself and hides it from the page, so the page gets a word of its own to know the line by.
func (l *wsLink) watch(every, answer time.Duration) {
	for {
		time.Sleep(every)
		if l.control(map[string]bool{"here": true}) != nil {
			return
		}
		ctx, cancel := context.WithTimeout(context.Background(), answer)
		err := l.c.Ping(ctx)
		cancel()
		if err != nil {
			l.c.CloseNow()
			return
		}
	}
}

// close does not wait for the other side's answer, which may never come
func (l *wsLink) close(code int, reason string) {
	status := websocket.StatusNormalClosure
	if code != 0 {
		status = websocket.StatusCode(4000 + code)
	}
	go l.c.Close(status, reason)
}

type wtLink struct {
	s      *webtransport.Session
	mu     sync.Mutex
	stream *webtransport.SendStream
}

func (l *wtLink) send(p []byte) error { return l.s.SendDatagram(p) }

func (l *wtLink) receive() ([]byte, error) {
	return l.s.ReceiveDatagram(context.Background())
}

// control messages go as lines of text on one stream, which loses nothing
func (l *wtLink) control(msg any) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.stream == nil {
		s, err := l.s.OpenUniStream()
		if err != nil {
			return err
		}
		l.stream = s
	}
	b, _ := json.Marshal(msg)
	_, err := l.stream.Write(append(b, '\n'))
	return err
}

func (l *wtLink) close(code int, reason string) {
	go l.s.CloseWithError(webtransport.SessionErrorCode(code), reason)
}

// realAddress is who asks. Only the web server in front is believed when it
// speaks for another; it puts the address it saw itself last.
func (h *hub) realAddress(r *http.Request) string {
	host, _, _ := net.SplitHostPort(r.RemoteAddr)
	if a, err := netip.ParseAddr(host); h.behind && err == nil && a.Unmap().IsLoopback() {
		said := r.Header.Values("X-Forwarded-For")
		if len(said) > 0 {
			all := strings.Split(said[len(said)-1], ",")
			if a, err := netip.ParseAddr(strings.TrimSpace(all[len(all)-1])); err == nil {
				host = a.Unmap().String()
			}
		}
	}
	return host
}

func (h *hub) serveWebSocket(w http.ResponseWriter, r *http.Request) {
	if !h.originOK(r) {
		http.Error(w, "wrong origin", http.StatusForbidden)
		return
	}
	real := h.realAddress(r)
	if a, err := netip.ParseAddr(real); err != nil || h.door.open(a, time.Now()) != nil {
		h.m.refused.Add(1)
		http.Error(w, "too many connections", http.StatusTooManyRequests)
		return
	}
	s, no := h.enter(r.URL.Query(), real)
	c, err := websocket.Accept(w, r, &websocket.AcceptOptions{InsecureSkipVerify: true, CompressionMode: websocket.CompressionDisabled})
	if err != nil {
		if s != nil {
			s.lost(nil)
		}
		return
	}
	// A browser hides from the page why it was turned away at the door, so it
	// is let in to be told.
	ws := &wsLink{c: c}
	if no != nil {
		ws.close(refused, no.Error())
		ws.receive()
		return
	}
	go ws.watch(h.wsEvery, h.wsAnswer)
	var l link = ws
	if s.line != nil {
		l = newSlowLink(l, s.line)
	}
	s.serve(l)
}

func (h *hub) serveWebTransport(wt *webtransport.Server, lossy *lossyConn) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if !h.originOK(r) {
			http.Error(w, "wrong origin", http.StatusForbidden)
			return
		}
		host, _, _ := net.SplitHostPort(r.RemoteAddr)
		s, no := h.enter(r.URL.Query(), host)
		c, err := wt.Upgrade(w, r)
		if err != nil {
			if s != nil {
				s.lost(nil)
			}
			return
		}
		if no != nil {
			c.CloseWithError(refused, no.Error())
			return
		}
		if s.line != nil && lossy != nil {
			lossy.lines.Store(r.RemoteAddr, s.line)
			defer lossy.lines.Delete(r.RemoteAddr)
		}
		s.serve(&wtLink{s: c})
	}
}

// slowLink is a link over TCP on the made-up line.
type slowLink struct {
	link
	out, back *stream
	in        chan got
	stop      chan struct{}
	once      sync.Once
}

type got struct {
	p   []byte
	err error
}

func newSlowLink(l link, ln *line) *slowLink {
	s := &slowLink{link: l, out: newStream(ln, down), back: newStream(ln, up), in: make(chan got, 1024), stop: make(chan struct{})}
	go func() {
		for {
			p, err := l.receive()
			g := got{append([]byte(nil), p...), err}
			s.back.send(func() {
				select {
				case s.in <- g:
				case <-s.stop:
				}
			})
			if err != nil {
				return
			}
		}
	}()
	return s
}

func (s *slowLink) send(p []byte) error {
	s.out.send(func() { s.link.send(p) })
	return nil
}

func (s *slowLink) receive() ([]byte, error) {
	select {
	case g := <-s.in:
		if g.err != nil {
			s.end()
		}
		return g.p, g.err
	case <-s.stop:
		return nil, net.ErrClosed
	}
}

func (s *slowLink) end() {
	s.once.Do(func() {
		close(s.stop)
		s.out.close()
		s.back.close()
	})
}

func (s *slowLink) close(code int, reason string) {
	s.end()
	s.link.close(code, reason)
}

// udpLink is a plain client on the same line, to compare with; -test only.
type udpLink struct {
	c    *net.UDPConn
	to   *net.UDPAddr
	line *line
	in   chan []byte
	stop chan struct{}
	once sync.Once
}

func (l *udpLink) send(p []byte) error {
	if l.line == nil {
		_, err := l.c.WriteToUDP(p, l.to)
		return err
	}
	l.line.packet(down, func() { l.c.WriteToUDP(p, l.to) })
	return nil
}

func (l *udpLink) receive() ([]byte, error) {
	select {
	case p := <-l.in:
		return p, nil
	case <-time.After(resumeFor):
		return nil, errLeft
	case <-l.stop:
		return nil, net.ErrClosed
	}
}

func (l *udpLink) control(any) error { return nil }
func (l *udpLink) close(int, string) { l.once.Do(func() { close(l.stop) }) }

// serveUDP relays plain game packets from one port to one game.
func (h *hub) serveUDP(c *net.UDPConn, game string, options url.Values) {
	peers := map[string]*udpLink{}
	var mu sync.Mutex
	for {
		buf := make([]byte, 4096)
		n, from, err := c.ReadFromUDP(buf)
		if err != nil {
			return
		}
		p := buf[:n]
		mu.Lock()
		l := peers[from.String()]
		if l == nil {
			s, err := h.open(h.games[game], game, from.IP.String(), "", parseLine(options, h.lineLost))
			if err != nil {
				mu.Unlock()
				continue
			}
			l = &udpLink{c: c, to: from, line: s.line, in: make(chan []byte, 256), stop: make(chan struct{})}
			peers[from.String()] = l
			go func() {
				s.serve(l)
				mu.Lock()
				delete(peers, from.String())
				mu.Unlock()
			}()
		}
		mu.Unlock()
		hand := func() {
			select {
			case l.in <- p:
			default:
			}
		}
		if l.line != nil {
			l.line.packet(up, hand)
		} else {
			hand()
		}
	}
}
