package main

import (
	"bytes"
	"crypto/rand"
	"encoding/base64"
	"errors"
	"log"
	"net"
	"net/http"
	"net/netip"
	"net/url"
	"slices"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"aqweb/ticket"
)

// hub knows the games, the players on them and the tickets already used.
type hub struct {
	key     []byte
	games   map[string]string // id -> address; the only addresses packets go to
	origins []string
	test    bool
	each    int       // sessions from one real address
	max     int       // sessions in all
	ports   [2]uint16 // of game servers on this machine a ticket may name
	far     [2]uint16 // of the site's game servers on other machines
	now     func() time.Time
	behind  bool // a web server on this machine is in front and tells the real address
	door    door
	from    netip.Prefix // one source address in here for each real one, if set
	back    *back        // sockets shared by all, with -batch
	m       metrics

	wsEvery, wsAnswer time.Duration

	mu      sync.Mutex
	used    map[string]int64 // number of a used ticket -> when it expires
	resume  map[string]*session
	count   map[string]int        // sessions by real address
	persons map[string]int        // sessions by the ticket's person
	sources map[string]netip.Addr // real address -> its source address
	next    netip.Addr
	all     map[*session]bool
}

func newHub(key []byte, games map[string]string, origins []string) *hub {
	return &hub{now: time.Now, wsEvery: wsEvery, wsAnswer: wsAnswer, each: 8, max: 200, key: key, games: games, origins: origins, used: map[string]int64{}, persons: map[string]int{}, all: map[*session]bool{}, resume: map[string]*session{},
		count: map[string]int{}, sources: map[string]netip.Addr{}}
}

func (h *hub) lineLost() { h.m.lineLost.Add(1) }

func (h *hub) originOK(r *http.Request) bool {
	return slices.Contains(h.origins, r.Header.Get("Origin"))
}

// why somebody is turned away, in words the page knows
var (
	errResume = errors.New("resume")
	errTicket = errors.New("ticket")
	errGame   = errors.New("game")
	errFull   = errors.New("full")
	errGone   = errors.New("gone")
	errStop   = errors.New("restart")
)

// enter lets a browser in: with a new ticket, or back with a resume token.
func (h *hub) enter(q url.Values, real string) (_ *session, no error) {
	if t := q.Get("r"); t != "" {
		h.mu.Lock()
		s := h.resume[t]
		delete(h.resume, t)
		h.mu.Unlock()
		// The token alone is enough: a phone that leaves the home network
		// comes back with another address.
		if s == nil {
			h.m.refused.Add(1)
			return nil, errResume
		}
		h.m.resumed.Add(1)
		return s, nil
	}

	now := h.now()
	t, err := ticket.Check(h.key, q.Get("t"), now)
	if err != nil {
		h.m.refused.Add(1)
		return nil, errTicket
	}
	h.mu.Lock()
	for id, until := range h.used {
		if now.Unix() > until {
			delete(h.used, id)
		}
	}
	_, again := h.used[t.ID]
	h.used[t.ID] = t.Expires
	h.mu.Unlock()
	if again {
		h.m.refused.Add(1)
		return nil, errTicket
	}
	// Nobody came in with it: the page's second way of connecting may show it
	// again, and is told the reason instead of "ticket".
	defer func() {
		if no != nil {
			h.mu.Lock()
			delete(h.used, t.ID)
			h.mu.Unlock()
		}
	}()
	var l *line
	if h.test {
		l = parseLine(q, h.lineLost)
	}
	addr, ok := h.games[t.Game]
	if t.Address != "" || t.Kind != "" {
		addr, ok = t.Address, h.mayReach(t.Address, t.Kind)
	}
	if !ok {
		h.m.refused.Add(1)
		return nil, errGame
	}
	return h.open(addr, t.Game, real, t.Person, l)
}

// mayReach: a ticket names a game server beside the relay, or, when it says
// so, one on another machine of the site's.
func (h *hub) mayReach(addr, kind string) bool {
	a, err := netip.ParseAddrPort(addr)
	if err != nil {
		return false
	}
	ports, there := h.ports, a.Addr() == netip.AddrFrom4([4]byte{127, 0, 0, 1})
	switch kind {
	case "":
	case ticket.Far:
		// with -test that other machine is this one
		ports, there = h.far, public(a.Addr()) || h.test && there
	default:
		return false
	}
	return there && a.Port() > 0 && a.Port() >= ports[0] && a.Port() <= ports[1]
}

// what IANA keeps for special purposes, and multicast and above
var special = func() (all []netip.Prefix) {
	for _, p := range strings.Fields(`0.0.0.0/8 10.0.0.0/8 100.64.0.0/10 127.0.0.0/8 169.254.0.0/16 172.16.0.0/12
		192.0.0.0/24 192.0.2.0/24 192.31.196.0/24 192.52.193.0/24 192.88.99.0/24 192.168.0.0/16 192.175.48.0/24
		198.18.0.0/15 198.51.100.0/24 203.0.113.0/24 224.0.0.0/3`) {
		all = append(all, netip.MustParsePrefix(p))
	}
	return all
}()

// public is an IPv4 address of somebody's machine on the internet.
func public(a netip.Addr) bool {
	return a.Is4() && !slices.ContainsFunc(special, func(p netip.Prefix) bool { return p.Contains(a) })
}

// source gives each real address its own on this machine, so that the game
// server counts and bans people one by one. Addresses are not given again
// while their people play.
func (h *hub) source(real string) *net.UDPAddr {
	if !h.from.IsValid() {
		return nil
	}
	a, ok := h.sources[real]
	if !ok {
		taken := map[netip.Addr]bool{}
		for _, t := range h.sources {
			taken[t] = true
		}
		for range 1 << 16 {
			if !h.next.IsValid() || !h.from.Contains(h.next) {
				h.next = h.from.Masked().Addr().Next()
			}
			a = h.next
			h.next = h.next.Next()
			if !taken[a] {
				break
			}
		}
		h.sources[real] = a
	}
	return &net.UDPAddr{IP: a.AsSlice()}
}

func (h *hub) open(addr, game, real, person string, l *line) (*session, error) {
	to, err := net.ResolveUDPAddr("udp", addr)
	if err != nil {
		return nil, err
	}
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.m.sessions.Load() >= int64(h.max) || h.count[real] >= h.each || (person != "" && h.persons[person] >= eachPerson) {
		h.m.refused.Add(1)
		return nil, errFull
	}
	s := &session{h: h, real: real, person: person, line: l, q: newQueue(), done: make(chan struct{}),
		packets: bucket{rate: upPackets}, bytes: bucket{rate: upBytes}}
	s.tally.game = game
	// another machine sees this one's address, whoever plays
	here := to.IP.IsLoopback()
	if h.back != nil && here {
		if s.game, err = h.back.open(s, h.source(real).AddrPort().Addr(), to.AddrPort()); err != nil {
			return nil, err
		}
	} else {
		var from *net.UDPAddr
		if here {
			from = h.source(real)
		}
		c, err := net.DialUDP("udp", from, to)
		if err != nil {
			return nil, err
		}
		s.game = c
		go s.fromGame(c)
	}
	h.count[real]++
	h.all[s] = true
	h.persons[person]++
	h.m.sessions.Add(1)
	h.m.opened.Add(1)
	go s.toBrowser()
	return s, nil
}

// stop ends every session and says why; nobody comes in after it.
func (h *hub) stop() int {
	h.mu.Lock()
	h.max = 0
	all := make([]*session, 0, len(h.all))
	for s := range h.all {
		all = append(all, s)
	}
	h.mu.Unlock()
	for _, s := range all {
		s.endWith(refused, errStop.Error())
	}
	return len(all)
}

type gameConn interface {
	Write([]byte) (int, error)
	Close() error
}

// session is one player's place: the socket the game server knows them by.
// It outlives the browser's link by resumeFor.
type session struct {
	h              *hub
	real, person   string
	game           gameConn
	heard          atomic.Int64 // when the game last said something; only with -batch
	line           *line
	q              *queue
	upMu           sync.Mutex // two links may meet while one takes over
	packets, bytes bucket
	tally          tally

	mu    sync.Mutex
	link  link
	timer *time.Timer
	token string
	ended bool
	done  chan struct{}
}

func (s *session) current() link {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.link
}

// serve runs the browser's side until the link is gone.
func (s *session) serve(l link) {
	b := make([]byte, 18)
	rand.Read(b)
	token := base64.RawURLEncoding.EncodeToString(b)

	s.mu.Lock()
	if s.ended {
		s.mu.Unlock()
		l.close(refused, errResume.Error())
		return
	}
	old := s.link
	s.link, s.token = l, token
	s.tally.came(l, time.Now())
	if s.timer != nil {
		s.timer.Stop()
		s.timer = nil
	}
	s.mu.Unlock()
	if old != nil {
		old.close(0, "taken over")
	}
	s.h.mu.Lock()
	s.h.resume[token] = s
	s.h.mu.Unlock()
	l.control(map[string]string{"resume": token})

	var err error
	for {
		var p []byte
		if p, err = l.receive(); err != nil {
			break
		}
		if bytes.Equal(p, leaving) {
			err = errLeft
			break
		}
		s.up(p)
	}
	if errors.Is(err, errLeft) {
		s.end()
		return
	}
	l.close(0, "")
	s.lost(l)
}

func (s *session) up(p []byte) {
	s.upMu.Lock()
	defer s.upMu.Unlock()
	in := time.Now()
	m := &s.h.m
	switch {
	case !allowedUp(p):
		m.dropKind.Add(1)
		s.tally.up.dropped.Add(1)
	case !s.packets.take(1, in) || !s.bytes.take(float64(len(p)), in):
		m.dropRate.Add(1)
		s.tally.up.dropped.Add(1)
	default:
		// a refused packet means the game server is gone; it may come back
		if _, err := s.game.Write(p); err == nil {
			m.up.Packets.Add(1)
			m.up.Bytes.Add(int64(len(p)))
			took := time.Since(in)
			m.upTime.add(took)
			s.tally.up.packets.Add(1)
			s.tally.up.wait.add(took)
		}
	}
}

func (s *session) fromGame(c *net.UDPConn) {
	var gone time.Time
	for {
		buf := make([]byte, 4096)
		n, err := c.Read(buf)
		if errors.Is(err, net.ErrClosed) {
			return
		}
		if err != nil {
			// nobody listens there; it may be starting again
			if gone.IsZero() {
				gone = time.Now()
			} else if time.Since(gone) > goneAfter {
				s.endWith(refused, errGone.Error())
				return
			}
			time.Sleep(50 * time.Millisecond)
			continue
		}
		gone = time.Time{}
		s.fromGamePacket(buf[:n], time.Now())
	}
}

// fromGamePacket keeps p and never waits.
func (s *session) fromGamePacket(p []byte, now time.Time) {
	i := item{data: p}
	if s.line == nil {
		i.in = now
	}
	if s.current() == nil {
		// nobody to take it; the engine asks again for what it needs
		s.h.m.dropGap.Add(1)
		s.tally.gap.Add(1)
		return
	}
	old, ok := s.q.push(i)
	s.h.m.dropOld.Add(int64(old))
	s.tally.down.dropped.Add(int64(old))
	if !ok {
		s.h.m.dropFull.Add(1)
		s.tally.down.dropped.Add(1)
		if l := s.current(); l != nil {
			l.close(0, "too slow")
		}
	}
}

func (s *session) toBrowser() {
	m := &s.h.m
	for {
		p, ok := s.q.pop()
		if !ok {
			select {
			case <-s.q.wake:
				continue
			case <-s.done:
				return
			}
		}
		l := s.current()
		if l == nil {
			m.dropGap.Add(1)
			s.tally.gap.Add(1)
			continue
		}
		if err := l.send(p.data); err != nil {
			m.dropSize.Add(1)
			s.tally.down.dropped.Add(1)
			continue
		}
		m.down.Packets.Add(1)
		s.tally.down.packets.Add(1)
		m.down.Bytes.Add(int64(len(p.data)))
		if endsSplitFrame(p.data) {
			m.split.Add(1)
		}
		if !p.in.IsZero() {
			took := time.Since(p.in)
			m.downTime.add(took)
			s.tally.down.wait.add(took)
		}
	}
}

// lost keeps the place for a while after the link l went away.
func (s *session) lost(l link) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.ended || s.link != l {
		return // another link has taken over
	}
	s.link = nil
	s.tally.last = time.Now()
	if s.timer == nil {
		s.timer = time.AfterFunc(resumeFor, s.end)
	}
}

func (s *session) end() { s.endWith(0, errLeft.Error()) }

func (s *session) endWith(code int, reason string) {
	s.mu.Lock()
	if s.ended {
		s.mu.Unlock()
		return
	}
	s.ended = true
	l := s.link
	s.link = nil
	token := s.token
	line := s.tally.line(time.Now())
	s.mu.Unlock()

	close(s.done)
	s.game.Close()
	if l != nil {
		l.close(code, reason)
	}
	h := s.h
	h.mu.Lock()
	delete(h.resume, token)
	delete(h.all, s)
	if h.persons[s.person]--; h.persons[s.person] <= 0 {
		delete(h.persons, s.person)
	}
	if h.count[s.real]--; h.count[s.real] <= 0 {
		delete(h.count, s.real)
		delete(h.sources, s.real)
	}
	h.mu.Unlock()
	if line != "" {
		log.Print(line)
	}
	h.m.sessions.Add(-1)
}
