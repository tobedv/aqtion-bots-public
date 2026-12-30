package main

import (
	"math/rand/v2"
	"net"
	"net/url"
	"strconv"
	"sync"
	"time"
)

// A line is a bad connection made up for a test, between the browser and
// the relay. Off unless the relay runs with -test.
type line struct {
	delay, jitter time.Duration // each way
	loss          float64       // 0..1, each way
	burst         float64       // mean number of packets lost in a row
	lost          func()

	mu     sync.Mutex
	losing [2]bool
}

const (
	up   = 0
	down = 1
)

func parseLine(q url.Values, lost func()) *line {
	num := func(k string, hi float64) float64 {
		v, _ := strconv.ParseFloat(q.Get(k), 64)
		return min(max(v, 0), hi)
	}
	l := &line{
		delay:  time.Duration(num("delay", 1000) * float64(time.Millisecond)),
		jitter: time.Duration(num("jitter", 1000) * float64(time.Millisecond)),
		loss:   num("loss", 90) / 100,
		burst:  max(1, num("burst", 50)),
		lost:   lost,
	}
	if l.delay+l.jitter == 0 && l.loss == 0 {
		return nil
	}
	return l
}

// loses walks between a good and a losing state, so that losses come in runs
// of the wanted mean length and add up to the wanted share.
func (l *line) loses(dir int) bool {
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.losing[dir] {
		l.losing[dir] = rand.Float64() >= 1/l.burst
	} else if l.loss > 0 {
		l.losing[dir] = rand.Float64() < l.loss/(1-l.loss)/l.burst
	}
	if l.losing[dir] {
		l.lost()
	}
	return l.losing[dir]
}

func (l *line) trip() time.Duration {
	return l.delay + time.Duration(rand.Float64()*float64(l.jitter))
}

// packet sends f over the line as a datagram goes: late, or not at all.
func (l *line) packet(dir int, f func()) {
	if !l.loses(dir) {
		time.AfterFunc(l.trip(), f)
	}
}

// A stream is TCP over the line. The kernel's own connection on this machine
// loses nothing, and no program may change that, so the wait after a loss is
// a MODEL: the lost piece comes again when a later piece shows the gap
// (that piece's sending + 1.25 round trips, RFC 8985) or after the
// retransmission time (a round trip + 200 ms), whichever is first, and all
// that follows waits for it.
type stream struct {
	l    *line
	dir  int
	mu   sync.Mutex
	cond *sync.Cond
	q    []*piece
	done bool
}

type piece struct {
	f       func()
	at      time.Time
	missing bool
}

func newStream(l *line, dir int) *stream {
	s := &stream{l: l, dir: dir}
	s.cond = sync.NewCond(&s.mu)
	go s.run()
	return s
}

func (s *stream) send(f func()) {
	now := time.Now()
	rtt := 2*s.l.delay + s.l.jitter
	s.mu.Lock()
	defer s.mu.Unlock()
	for _, p := range s.q {
		if again := now.Add(rtt*5/4 + s.l.delay); p.missing && again.Before(p.at) {
			p.at = again
		}
	}
	p := &piece{f: f, at: now.Add(s.l.trip())}
	if s.l.loses(s.dir) {
		p.missing = true
		p.at = now.Add(rtt + 200*time.Millisecond + s.l.delay)
	}
	s.q = append(s.q, p)
	s.cond.Signal()
}

func (s *stream) run() {
	s.mu.Lock()
	defer s.mu.Unlock()
	for {
		for len(s.q) == 0 && !s.done {
			s.cond.Wait()
		}
		if s.done {
			return
		}
		p := s.q[0]
		if wait := time.Until(p.at); wait > 0 {
			s.mu.Unlock()
			time.Sleep(min(wait, 5*time.Millisecond))
			s.mu.Lock()
			continue
		}
		s.q = s.q[1:]
		s.mu.Unlock()
		p.f()
		s.mu.Lock()
	}
}

func (s *stream) close() {
	s.mu.Lock()
	s.done = true
	s.cond.Signal()
	s.mu.Unlock()
}

// lossyConn puts the lines under QUIC itself: its packets are lost and late
// as on a real network, and its own recovery deals with it.
type lossyConn struct {
	net.PacketConn
	lines sync.Map // remote address -> *line
	in    chan arrived
}

type arrived struct {
	data []byte
	from net.Addr
	err  error
}

func newLossyConn(c net.PacketConn) *lossyConn {
	l := &lossyConn{PacketConn: c, in: make(chan arrived, 1024)}
	go func() {
		for {
			buf := make([]byte, 2048)
			n, from, err := c.ReadFrom(buf)
			a := arrived{buf[:n], from, err}
			if err != nil {
				l.in <- a
				return
			}
			if ln, ok := l.lines.Load(from.String()); ok {
				ln.(*line).packet(up, func() { l.in <- a })
			} else {
				l.in <- a
			}
		}
	}()
	return l
}

func (l *lossyConn) ReadFrom(p []byte) (int, net.Addr, error) {
	a := <-l.in
	return copy(p, a.data), a.from, a.err
}

func (l *lossyConn) WriteTo(p []byte, to net.Addr) (int, error) {
	ln, ok := l.lines.Load(to.String())
	if !ok {
		return l.PacketConn.WriteTo(p, to)
	}
	data := append([]byte(nil), p...)
	ln.(*line).packet(down, func() { l.PacketConn.WriteTo(data, to) })
	return len(p), nil
}

// deadlines would end the reader goroutine's wait; quic-go only uses them to shut down
func (l *lossyConn) SetReadDeadline(t time.Time) error {
	if !t.IsZero() {
		select {
		case l.in <- arrived{err: net.ErrClosed}:
		default:
		}
	}
	return nil
}
