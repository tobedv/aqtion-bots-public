package main

import (
	"encoding/json"
	"math"
	"net/http"
	"runtime"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

type direction struct {
	Packets, Bytes atomic.Int64
}

var bounds = []time.Duration{10, 20, 50, 100, 200, 500, 1000, 5000, 20000} // microseconds

type histogram struct {
	count [10]atomic.Int64
	sum   atomic.Int64
	n     atomic.Int64
}

func (h *histogram) add(d time.Duration) {
	i := 0
	for i < len(bounds) && d > bounds[i]*time.Microsecond {
		i++
	}
	h.count[i].Add(1)
	h.sum.Add(int64(d))
	h.n.Add(1)
}

func (h *histogram) json() any {
	b := map[string]int64{}
	for i := range h.count {
		name := "more"
		if i < len(bounds) {
			name = (bounds[i] * time.Microsecond).String()
		}
		b[name] = h.count[i].Load()
	}
	mean := 0.0
	if n := h.n.Load(); n > 0 {
		mean = float64(h.sum.Load()) / float64(n) / 1000
	}
	return map[string]any{"packets": h.n.Load(), "meanUs": mean, "upTo": b}
}

type metrics struct {
	up, down direction
	// time from a packet's arrival at the relay to its handing on
	upTime, downTime histogram

	dropOld, dropSize, dropRate, dropKind, dropGap, dropFull atomic.Int64
	lineLost                                                 atomic.Int64
	sessions, opened, resumed, refused                       atomic.Int64
	split                                                    atomic.Int64 // frames too large for one packet
}

func cpuSeconds() (user, system float64) {
	var u syscall.Rusage
	syscall.Getrusage(syscall.RUSAGE_SELF, &u)
	return float64(u.Utime.Nano()) / 1e9, float64(u.Stime.Nano()) / 1e9
}

func (m *metrics) ServeHTTP(w http.ResponseWriter, _ *http.Request) {
	user, system := cpuSeconds()
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(map[string]any{
		"cpuSeconds": map[string]float64{"user": user, "system": system},
		"up":         map[string]any{"packets": m.up.Packets.Load(), "bytes": m.up.Bytes.Load(), "time": m.upTime.json()},
		"down":       map[string]any{"packets": m.down.Packets.Load(), "bytes": m.down.Bytes.Load(), "time": m.downTime.json(), "split": m.split.Load()},
		"dropped": map[string]int64{
			"old": m.dropOld.Load(), "size": m.dropSize.Load(), "rate": m.dropRate.Load(),
			"kind": m.dropKind.Load(), "gap": m.dropGap.Load(), "full": m.dropFull.Load(), "testLine": m.lineLost.Load(),
		},
		"sessions": map[string]int64{
			"now": m.sessions.Load(), "opened": m.opened.Load(), "resumed": m.resumed.Load(), "refused": m.refused.Load(),
		},
	})
}

// health is one line for the site: may somebody come in, and what it costs.
func (h *hub) health(release string) http.HandlerFunc {
	type look struct {
		at  time.Time
		cpu float64
	}
	var mu sync.Mutex
	now := func() look { u, s := cpuSeconds(); return look{time.Now(), u + s} }
	was, share := now(), 0.0
	go func() {
		for range time.Tick(10 * time.Second) {
			n := now()
			mu.Lock()
			share = (n.cpu - was.cpu) / n.at.Sub(was.at).Seconds()
			was = n
			mu.Unlock()
		}
	}()
	return func(w http.ResponseWriter, _ *http.Request) {
		mu.Lock()
		cpu := share
		mu.Unlock()
		var mem runtime.MemStats
		runtime.ReadMemStats(&mem)
		n := h.m.sessions.Load()
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]any{
			"ok": true, "players": n, "max": h.max, "full": n >= int64(h.max), "release": release,
			"cpuOfOneCore": math.Round(cpu*1000) / 1000, "memoryMB": mem.Sys >> 20,
		})
	}
}
