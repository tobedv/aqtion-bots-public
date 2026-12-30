// Three ways to drive the engine. frame(true) may draw, frame(false) reads
// input and packets, predicts and sends, but draws nothing.
//
//   raf    everything once per refresh of the screen
//   split  drawing once per refresh; the rest every few milliseconds, and at
//          once when a packet comes
//   free   a loop that never waits for the screen: draws as often as the
//          graphics chip allows, or `most` times a second

export const LOOP_NAMES = {
  free: 'free of the screen',
  split: 'input free, drawing with the screen',
  raf: 'all with the screen',
}

// `stepsASecond` says cl_maxfps, which a key can change at any time.
export function createLoop(frame, gpuBusy, stepsASecond = () => 0) {
  // the shortest wait a browser gives a repeated timer
  const SHORTEST = 4
  // a task with a delay has no such minimum, and is hardly ever later than this
  const LATE = 1.2
  const exact = !!globalThis.scheduler?.postTask
  let gap = 0
  let due = 0
  let step = 0
  let stepDue = 0
  let looked = 0
  let mode
  let run = 0

  // a task of its own that no timer clamp slows down
  const channel = new MessageChannel()
  let onTurn
  const goOn = (of) => of === run && onTurn?.()
  channel.port1.onmessage = (e) => goOn(e.data)
  const turn = () => channel.port2.postMessage(run)

  // Rests the processor until `next` or the next command. A picture may come a little late, but a command that
  // covers 5 ms and then one of 10 go out unevenly too: up to just before it, and turns for what is left.
  function rest(next) {
    const mine = run
    const now = performance.now()
    const left = stepDue - now
    if (exact && left > LATE) {
      // a delay counts in whole milliseconds
      const delay = Math.max(1, Math.min(Math.round(next - now), Math.floor(left - LATE + 1)))
      scheduler.postTask(() => goOn(mine), { delay, priority: 'user-blocking' })
    } else if (!exact && Math.min(next - now, left) > SHORTEST / 2) setTimeout(goOn, 0, mine)
    else turn()
  }

  // when the engine has its next command to send, whatever the pictures do
  function countStep(now) {
    if (now - looked > 250) {
      looked = now
      const ms = Math.floor(1000 / Math.min(Math.max(stepsASecond() || 250, 10), 250))
      if (ms !== step) stepDue = 0
      step = ms
    }
    // the engine counts whole milliseconds: from the middle of one, a little late is never one more
    if (now >= stepDue) stepDue = Math.max(stepDue + step, Math.floor(now) + 0.5)
  }

  function start(next, most = 0) {
    mode = next
    gap = most ? 1000 / most : 0
    due = stepDue = looked = 0
    const mine = ++run
    onTurn = undefined

    if (mode !== 'free') {
      const onRefresh = () => {
        if (mine !== run) return
        requestAnimationFrame(onRefresh)
        frame(true)
      }
      requestAnimationFrame(onRefresh)
    }
    if (mode === 'split') {
      // 250 a second is the engine's own pace; anything faster costs a whole processor core
      onTurn = () => {
        if (mine !== run) return
        const now = performance.now()
        frame(false)
        countStep(now)
        rest(now + SHORTEST)
      }
      turn()
    }
    if (mode === 'free') {
      onTurn = () => {
        if (mine !== run) return
        const now = performance.now()
        const draw = now >= due && !gpuBusy()
        // keeps the pace over many pictures, but never runs to catch up
        if (draw) due = Math.max(due + gap, now)
        frame(draw)
        countStep(now)
        if (gap) rest(due)
        else turn()
      }
      turn()
    }
  }

  return {
    start,
    stop() {
      run++
      onTurn = undefined
    },
    packet() {
      if (mode === 'split') frame(false)
    },
    // Chrome holds a page's timers and messages back from a press until the next
    // refresh. A turn inside the event itself sends the shot at once.
    press() {
      if (mode === 'split') frame(false)
      if (mode === 'free') frame(true)
    },
    get mode() {
      return mode
    },
  }
}
