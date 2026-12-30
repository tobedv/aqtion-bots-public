export function createSound(worklet) {
  let ctx, node

  return {
    // the engine wants an answer at once; the node follows when it is loaded
    open(rate) {
      try {
        ctx = new AudioContext({ sampleRate: rate, latencyHint: 'interactive' })
      } catch {
        return 0
      }
      const mine = ctx
      mine.audioWorklet.addModule(worklet()).then(() => {
        if (ctx !== mine) return
        node = new AudioWorkletNode(mine, 'ring', { numberOfInputs: 0, outputChannelCount: [2] })
        node.connect(mine.destination)
      })
      return ctx.sampleRate
    },
    close() {
      ctx?.close()
      ctx = node = undefined
    },
    played: () => (ctx ? Math.floor(ctx.currentTime * ctx.sampleRate) : 0),
    write(start, samples) {
      node?.port.postMessage({ start, samples }, [samples.buffer])
    },
    pause(paused) {
      if (paused) ctx?.suspend()
      else ctx?.resume()
    },
    // browsers keep sound off until the first click or key
    wake() {
      if (ctx?.state === 'suspended') ctx.resume()
    },
  }
}
