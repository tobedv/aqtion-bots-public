// What a loop really gives: pictures drawn, how even they come, and how old
// the newest mouse movement in a picture is: when it is drawn, and when the
// browser takes it for the screen. What the browser and the screen add after
// that, no page can see.

const SIZE = 4096
const sorted = (a) => Float64Array.from(a).sort()
const at = (a, q) => (a.length ? a[Math.min(a.length - 1, Math.floor(a.length * q))] : 0)
const mean = (a) => (a.length ? a.reduce((s, v) => s + v, 0) / a.length : 0)

export function createStats(newestInput, signal) {
  let frames = []
  let ages = []
  let taken = []
  let withScreen = true
  let spent = 0
  let calls = 0
  let refreshes = 0
  let last = 0
  let lastInput = 0
  let since = performance.now()

  // counts only while the mouse moves; a still mouse has no age
  const take = (now) => {
    if (lastInput && now - newestInput() < 10 && taken.length < SIZE * 8) taken.push(now - lastInput)
  }

  const onRefresh = () => {
    if (signal.aborted) return
    refreshes++
    if (!withScreen) take(performance.now())
    requestAnimationFrame(onRefresh)
  }
  requestAnimationFrame(onRefresh)

  return {
    // a picture drawn at the refresh is the one taken at that refresh
    drawnWithScreen(yes) {
      withScreen = yes
    },
    drawn(now = performance.now(), input = newestInput()) {
      if (last && frames.length < SIZE * 8) frames.push(now - last)
      last = now
      if (input !== lastInput && ages.length < SIZE * 8) ages.push(now - input)
      lastInput = input
      if (withScreen) take(now)
    },
    ran(ms) {
      calls++
      spent += ms
    },
    // numbers since the last call
    take() {
      const now = performance.now()
      const s = (now - since) / 1000
      const f = sorted(frames)
      const a = sorted(ages)
      const k = sorted(taken)
      const out = {
        seconds: +s.toFixed(2),
        fps: +(frames.length / s).toFixed(1),
        refresh: +(refreshes / s).toFixed(1),
        frameMs: { median: +at(f, 0.5).toFixed(2), p99: +at(f, 0.99).toFixed(2), max: +at(f, 1).toFixed(2) },
        inputAgeMs: { n: a.length, mean: +mean(a).toFixed(2), median: +at(a, 0.5).toFixed(2), p95: +at(a, 0.95).toFixed(2) },
        takenAgeMs: { n: k.length, mean: +mean(k).toFixed(2), median: +at(k, 0.5).toFixed(2), p95: +at(k, 0.95).toFixed(2) },
        turns: Math.round(calls / s),
        busy: +(spent / (now - since)).toFixed(3),
      }
      frames = []
      ages = []
      taken = []
      spent = calls = refreshes = 0
      since = now
      return out
    },
  }
}
