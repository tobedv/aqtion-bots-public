package main

import (
	"encoding/binary"
	"sync"
	"time"
)

// Bits of a game packet's first word (src/common/net/chan.c).
const (
	reliableBit = 1 << 31
	fragmentBit = 1 << 30
	outOfBand   = 0xffffffff
)

// replaceable says whether a newer packet makes this one worthless. A part
// of a split message is not: without it the whole message is lost. Neither
// is one that carries text the other side must have, nor a greeting.
func replaceable(p []byte) bool {
	if len(p) < 8 {
		return false
	}
	w := binary.LittleEndian.Uint32(p)
	return w != outOfBand && w&(reliableBit|fragmentBit) == 0
}

// endsSplitFrame: the last part of a frame too large for one packet. What the engine
// splits on entering carries text that must arrive, and is not counted.
func endsSplitFrame(p []byte) bool {
	if len(p) < 10 {
		return false
	}
	return binary.LittleEndian.Uint32(p)&(reliableBit|fragmentBit) == fragmentBit && p[9]&0x80 == 0
}

type item struct {
	data []byte
	in   time.Time // when the relay got it; zero: do not time it
}

const (
	queueUpdates = 4   // updates that may wait: 0.4 s at ten a second
	queueAll     = 128 // everything; past that the link is given up
)

// queue holds what the browser's link has not taken yet.
type queue struct {
	mu      sync.Mutex
	items   []item
	updates int
	wake    chan struct{}
}

func newQueue() *queue { return &queue{wake: make(chan struct{}, 1)} }

// push adds p. It answers how many old updates went for it, and false when
// even what must arrive does not fit.
func (q *queue) push(p item) (dropped int, ok bool) {
	q.mu.Lock()
	defer q.mu.Unlock()
	fresh := replaceable(p.data)
	if fresh && q.updates >= queueUpdates {
		for i := range q.items {
			if replaceable(q.items[i].data) {
				q.items = append(q.items[:i], q.items[i+1:]...)
				q.updates--
				dropped++
				break
			}
		}
	}
	if len(q.items) >= queueAll {
		return dropped, false
	}
	q.items = append(q.items, p)
	if fresh {
		q.updates++
	}
	select {
	case q.wake <- struct{}{}:
	default:
	}
	return dropped, true
}

func (q *queue) pop() (item, bool) {
	q.mu.Lock()
	defer q.mu.Unlock()
	if len(q.items) == 0 {
		return item{}, false
	}
	p := q.items[0]
	q.items[0] = item{}
	q.items = q.items[1:]
	if replaceable(p.data) {
		q.updates--
	}
	return p, true
}
