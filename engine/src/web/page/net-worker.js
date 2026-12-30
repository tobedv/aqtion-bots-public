// The network in a thread of its own: takes the engine's packets from shared memory and puts what comes there. Neither
// the page nor a picture can hold it up.
import { createNet } from './net.js'
import { PACKET, WORD } from './shared.js'

let words, bytes, view, at, net

const word = (name) => (at >> 2) + WORD[name]
const place = (queue, n) => words[word(queue)] + ((n >>> 0) % words[word('packets')]) * words[word('stride')]

function take(data) {
  const n = Atomics.load(words, word('packetsIn'))
  if (((n - Atomics.load(words, word('packetsRead'))) | 0) >= words[word('packets')]) return
  const p = place('in', n)
  const length = Math.min(data.length, PACKET.most)
  bytes.set(length < data.length ? data.subarray(0, length) : data, p + PACKET.data)
  words[(p + PACKET.length) >> 2] = length
  Atomics.add(words, word('packetsIn'), 1)
  Atomics.add(words, word('wake'), 1)
  Atomics.notify(words, word('wake'), 1)
}

function sendAll() {
  for (;;) {
    const n = Atomics.load(words, word('packetsSent'))
    if (n === Atomics.load(words, word('packetsOut'))) return
    const p = place('out', n)
    const length = words[(p + PACKET.length) >> 2]
    globalThis.onSent?.(view.getFloat64(p + PACKET.time, true), view.getFloat64(p + PACKET.input, true), length)
    net.send(bytes.slice(p + PACKET.data, p + PACKET.data + length))
    Atomics.add(words, word('packetsSent'), 1)
  }
}

async function watch() {
  for (;;) {
    const n = Atomics.load(words, word('packetsOut'))
    sendAll()
    const w = Atomics.waitAsync(words, word('packetsOut'), n)
    if (w.async) await w.value
  }
}

const tell = () => postMessage({ count: net.count, kind: net.kind })

onmessage = async ({ data }) => {
  switch (data.do) {
    case 'start':
      at = data.at
      // both queues lie in the memory's first part, so a later growth does not matter
      words = new Int32Array(data.memory.buffer)
      bytes = new Uint8Array(data.memory.buffer)
      view = new DataView(data.memory.buffer)
      net = createNet({
        onPacket(packet) {
          globalThis.onCame?.(packet)
          take(packet)
        },
        onState: (kind) => postMessage({ state: kind, count: net.count, kind: net.kind }),
        onEnd: (reason) => postMessage({ end: reason }),
      })
      watch()
      setInterval(tell, 500)
      break
    case 'connect':
      try {
        await net.connect(...data.args)
        postMessage({ connected: true, count: net.count, kind: net.kind })
      } catch (e) {
        postMessage({ connected: false, message: e.message, final: e.final })
      }
      break
    case 'close':
      sendAll()
      net.close()
      Atomics.store(words, word('netLeft'), 1)
      break
    case 'drop':
      net.drop()
  }
}
