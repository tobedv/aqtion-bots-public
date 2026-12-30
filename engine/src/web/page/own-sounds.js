// A player's own sounds are turned down when they are chosen (lib/own-sounds.ts of the site). Their store lies open to
// any script, so the game looks again: only what that makes, a header of 44 bytes and 16 bits, and no louder.

/** Whether these bytes are such a file, within [highest sample, loudest 50 ms]. */
export function fits(bytes, [peak, loud] = []) {
  if (!(peak >= 0 && loud >= 0) || bytes.length < 46) return false
  const d = new DataView(bytes.buffer, bytes.byteOffset, bytes.length)
  const tag = (at, text) => [...text].every((c, i) => bytes[at + i] === c.charCodeAt(0))
  const channels = d.getUint16(22, true)
  const rate = d.getUint32(24, true)
  const size = d.getUint32(40, true)
  if (!tag(0, 'RIFF') || !tag(8, 'WAVEfmt ') || !tag(36, 'data')) return false
  if (d.getUint32(16, true) !== 16 || d.getUint16(20, true) !== 1 || d.getUint16(34, true) !== 16) return false
  if (channels < 1 || channels > 2 || rate < 6000 || rate > 48000) return false
  if (size !== bytes.length - 44 || size % (channels * 2)) return false

  const frames = size / (channels * 2)
  const span = Math.min(Math.floor(rate / 20), frames)
  const power = new Float64Array(frames + 1)
  for (let i = 0; i < frames; i++) {
    let sum = 0
    for (let c = 0; c < channels; c++) {
      const v = d.getInt16(44 + (i * channels + c) * 2, true) / 32768
      if (Math.abs(v) > peak) return false
      sum += v * v
    }
    power[i + 1] = power[i] + sum / channels
  }
  const most = (loud + 1e-4) ** 2 * span
  for (let i = 0; i <= frames - span; i += Math.floor(rate / 100)) if (power[i + span] - power[i] > most) return false
  return true
}
