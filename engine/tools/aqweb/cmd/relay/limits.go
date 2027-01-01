package main

import (
	"bytes"
	"time"
)

const (
	maxUp      = 1400 // the engine's own packets stay under this
	upPackets  = 300  // a second; the client sends cl_maxfps of them, 250 at most, and at once on a shot
	upBytes    = 64 << 10
	eachPerson = 2               // places of one person: an old tab may still hold one
	goneAfter  = 5 * time.Second // nobody listens where the game was
	resumeFor  = 30 * time.Second
	wsEvery    = 5 * time.Second  // a WebSocket is asked whether anybody is there; QUIC does it by itself, as often
	wsAnswer   = 10 * time.Second // and given up without an answer
)

// bucket allows a rate with a second's worth of burst.
type bucket struct {
	rate, have float64
	last       time.Time
}

func (b *bucket) take(n float64, now time.Time) bool {
	if b.last.IsZero() {
		b.have = b.rate
	} else {
		b.have = min(b.rate, b.have+now.Sub(b.last).Seconds()*b.rate)
	}
	b.last = now
	if b.have < n {
		return false
	}
	b.have -= n
	return true
}

var greetings = [][]byte{[]byte("getchallenge"), []byte("connect ")}

// allowedUp keeps a browser to playing: of the packets outside a connection
// only the two that open one pass, so not the server console's.
func allowedUp(p []byte) bool {
	if len(p) < 8 || len(p) > maxUp {
		return false
	}
	if !bytes.HasPrefix(p, []byte("\xff\xff\xff\xff")) {
		return true
	}
	for _, g := range greetings {
		if bytes.HasPrefix(p[4:], g) {
			return true
		}
	}
	return false
}
