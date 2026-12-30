package main

import (
	"fmt"
	"math/bits"
	"strings"
	"sync/atomic"
	"time"
)

// waits is what a histogram is to the whole relay for one session: steps of a
// quarter of a doubling, in microseconds, so that a share of all waits can be told.
type waits struct {
	count   [108]atomic.Uint32
	longest atomic.Int64
}

func (w *waits) add(d time.Duration) {
	us := uint64(max(d, 0) / time.Microsecond)
	i := int(us)
	if n := bits.Len64(us); n > 2 {
		i = (n-2)*4 + int(us>>(n-3))&3
	}
	w.count[min(i, len(w.count)-1)].Add(1)
	for was := w.longest.Load(); int64(d) > was && !w.longest.CompareAndSwap(was, int64(d)); was = w.longest.Load() {
	}
}

// most is a time that 95 of 100 waits stayed within, at most a quarter too long.
func (w *waits) most() time.Duration {
	all, sum := 0, 0
	for i := range w.count {
		all += int(w.count[i].Load())
	}
	longest := time.Duration(w.longest.Load())
	for i := range w.count {
		if sum += int(w.count[i].Load()); sum*100 >= all*95 {
			us := i + 1
			if i >= 4 {
				us = (4 + i%4 + 1) << (i/4 - 1)
			}
			return min(time.Duration(us)*time.Microsecond, longest)
		}
	}
	return longest
}

func (w *waits) String() string {
	ms := func(d time.Duration) float64 { return float64(d) / float64(time.Millisecond) }
	return fmt.Sprintf("95%% %.2f ms, longest %.2f ms", ms(w.most()), ms(time.Duration(w.longest.Load())))
}

// way counts one direction of a session.
type way struct {
	packets, dropped atomic.Int64
	wait             waits
}

func (w *way) String() string {
	return fmt.Sprintf("%d packets, %d dropped, wait %s", w.packets.Load(), w.dropped.Load(), &w.wait)
}

// tally is what the journal gets when a session ends, because the counters of
// all sessions go with the next restart. Nothing in it says who played.
type tally struct {
	game     string
	up, down way
	gap      atomic.Int64 // came while nobody was there; lost only for one who came back

	// under the session's mu
	first, last time.Time
	by          []string // the kinds of link, in turn
}

func (t *tally) came(l link, now time.Time) {
	if t.first.IsZero() {
		t.first = now
	} else {
		t.down.dropped.Add(t.gap.Load())
	}
	t.gap.Store(0)
	t.last = time.Time{}
	if k := kind(l); len(t.by) == 0 || t.by[len(t.by)-1] != k {
		t.by = append(t.by, k)
	}
}

func kind(l link) string {
	switch l := l.(type) {
	case *wtLink:
		return "webtransport"
	case *wsLink:
		return "websocket"
	case *slowLink:
		return kind(l.link)
	}
	return "udp"
}

// line is empty for a session no browser got as far as playing on.
func (t *tally) line(now time.Time) string {
	if t.first.IsZero() {
		return ""
	}
	if !t.last.IsZero() {
		now = t.last
	}
	game := []rune(t.game)
	return fmt.Sprintf("ended: game %q, %s, %s; down %s; up %s", string(game[:min(len(game), 8)]),
		now.Sub(t.first).Round(time.Second), strings.Join(t.by, "+"), &t.down, &t.up)
}
