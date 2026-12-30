// Plays a ring the main thread fills ahead of time. Both sides count frames
// of the same audio clock, so a position needs no message.
const SIZE = 0x8000

class Ring extends AudioWorkletProcessor {
  constructor() {
    super()
    this.ring = new Float32Array(SIZE * 2)
    this.port.onmessage = ({ data: { start, samples } }) => {
      let p = (start % SIZE) * 2
      for (let i = 0; i < samples.length; i++) {
        this.ring[p] = samples[i] / 32768
        if (++p === SIZE * 2) p = 0
      }
    }
  }

  process(inputs, [[left, right]]) {
    let p = (currentFrame % SIZE) * 2
    for (let i = 0; i < left.length; i++) {
      left[i] = this.ring[p]
      right[i] = this.ring[p + 1]
      // silence, not an echo, if the main thread falls behind
      this.ring[p] = this.ring[p + 1] = 0
      p = (p + 2) % (SIZE * 2)
    }
    return true
  }
}

registerProcessor('ring', Ring)
