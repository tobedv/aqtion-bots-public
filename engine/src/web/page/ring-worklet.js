// Plays the engine's own sound ring from shared memory, and says how far it is.
class Shared extends AudioWorkletProcessor {
  constructor({ processorOptions: { buffer, ring, frames, played } }) {
    super()
    this.ring = new Int16Array(buffer, ring, frames * 2)
    this.words = new Int32Array(buffer, 0)
    this.frames = frames
    this.played = played
  }

  process(inputs, [[left, right]]) {
    let p = (currentFrame % this.frames) * 2
    for (let i = 0; i < left.length; i++) {
      left[i] = this.ring[p] / 32768
      right[i] = this.ring[p + 1] / 32768
      // silence, not an echo, if the engine falls behind
      this.ring[p] = this.ring[p + 1] = 0
      p = (p + 2) % (this.frames * 2)
    }
    Atomics.store(this.words, this.played, currentFrame + left.length)
    return true
  }
}

registerProcessor('shared', Shared)
