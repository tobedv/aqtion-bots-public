// Carries the engine's packets to the relay. WebTransport first, WebSocket
// if there is none or it does not get through. A lost link is taken up again
// with the resume token of the last one, without the game noticing more
// than the gap.

const RESUME_MS = 30_000
const OPEN_MS = 4_000
// where UDP is blocked nothing answers WebTransport: soon the other way is tried beside it
const BESIDE_MS = 1_200
// the relay says a word on a WebSocket every 5 s, whatever the game does
const QUIET_S = 12
const LEAVE = new TextEncoder().encode('leave')
// the relay keeps the place of a lost player, not of one who left
const goodbye = (link) => {
  link?.send(LEAVE)
  setTimeout(() => link?.close(), 200)
}

const wait = (ms) => new Promise((r) => setTimeout(r, ms))
const bytes = (b64) => Uint8Array.from(atob(b64), (c) => c.charCodeAt(0))

async function openWebTransport(relay, query, on, signal) {
  if (!('WebTransport' in globalThis)) throw new Error('this browser has no WebTransport')
  const options = { congestionControl: 'low-latency' }
  if (relay.hash) options.serverCertificateHashes = [{ algorithm: 'sha-256', value: bytes(relay.hash) }]
  const wt = new WebTransport(`${relay.wt}?${query}`, options)
  const closed = wt.closed.then((i) => (i.closeCode === REFUSED.wt ? i.reason : undefined), () => {})
  signal.addEventListener('abort', () => wt.close())
  await wt.ready

  const { datagrams } = wt
  datagrams.incomingHighWaterMark = 64
  datagrams.outgoingHighWaterMark = 16
  const writer = (datagrams.createWritable?.() ?? datagrams.writable).getWriter()

  ;(async () => {
    const reader = datagrams.readable.getReader()
    for (;;) {
      const { value, done } = await reader.read()
      if (done) break
      on.packet(value)
    }
  })().catch(() => {})
  ;(async () => {
    const streams = wt.incomingUnidirectionalStreams.getReader()
    const { value } = await streams.read()
    let text = ''
    const lines = value.pipeThrough(new TextDecoderStream()).getReader()
    for (;;) {
      const { value: part, done } = await lines.read()
      if (done) break
      text += part
      const whole = text.split('\n')
      text = whole.pop()
      for (const line of whole) on.control(JSON.parse(line))
    }
  })().catch(() => {})
  closed.then(on.close)

  return {
    kind: 'WebTransport',
    // a packet too large for a datagram is lost here and counted; the engine
    // is told the size to keep to (net_maxmsglen)
    send(data) {
      if (data.length > datagrams.maxDatagramSize) return false
      writer.write(data).catch(() => {})
      return true
    },
    close: () => wt.close(),
  }
}

async function openWebSocket(relay, query, on, signal) {
  const ws = new WebSocket(`${relay.ws}?${query}`)
  ws.binaryType = 'arraybuffer'
  signal.addEventListener('abort', () => ws.close())
  let quiet = 0
  let heard = false
  ws.onmessage = ({ data }) => {
    quiet = 0
    if (typeof data !== 'string') return on.packet(new Uint8Array(data))
    const msg = JSON.parse(data)
    // a relay from before never says it: then nothing is to be read from its silence
    if (msg.here) heard = true
    on.control(msg)
  }
  await new Promise((ok, no) => {
    ws.onopen = ok
    ws.onerror = ws.onclose = () => no(new Error('WebSocket did not open'))
  })
  ws.onerror = null
  // A line can die without a word, and closing it then waits for an answer: so it ends here at once. Seconds are
  // counted, not read from the clock: a page that was asleep has to hear first what has come meanwhile.
  const watch = setInterval(() => {
    if (!heard || ++quiet < QUIET_S) return
    ws.close()
    gone()
  }, 1000)
  const gone = (reason) => {
    clearInterval(watch)
    ws.onclose = ws.onmessage = null
    on.close(reason)
  }
  ws.onclose = (e) => gone(e.code === REFUSED.ws ? e.reason : undefined)

  return {
    kind: 'WebSocket',
    // old moves are worth nothing: skip some rather than queue them
    send(data) {
      if (ws.bufferedAmount > 8192) return false
      ws.send(data)
      return true
    },
    close: () => ws.close(),
  }
}

// What the relay closes with when there is no coming back; the reason says why.
const REFUSED = { wt: 3, ws: 4003 }
const USED = new Set(['ticket', 'resume'])

export function createNet({ onPacket, onState, onEnd }) {
  const count = { in: 0, out: 0, inBytes: 0, outBytes: 0, notSent: 0, resumed: 0 }
  let link
  let resume
  let worked
  // the ways in, each to its relay; and the relay that has our place
  let ways = []
  let home
  let ended = false
  let generation = 0

  // One way in. The relay lets one link in for a ticket and tells it so with the token for coming back; one it turns
  // away opens as well, so only the token counts.
  function enter({ open, relay, query }, mine) {
    const off = new AbortController()
    let dropped = false
    let link
    const came = new Promise((ok, no) => {
      let inside = false
      link = open(relay, query, {
        packet(data) {
          if (mine !== generation || dropped) return
          count.in++
          count.inBytes += data.length
          onPacket(data)
        },
        control(msg) {
          if (mine !== generation || dropped || !msg.resume) return
          resume = msg.resume
          inside = true
          link.then(ok)
        },
        // `final` is why the relay will not have us
        close(final) {
          if (dropped) return
          if (inside) lost(mine, final)
          else no(Object.assign(new Error(`not let in: ${final ?? 'closed'}`), { final }))
        },
      }, off.signal)
      link.catch(no)
      setTimeout(() => no(new Error('no answer')), OPEN_MS)
    })
    // one that comes too late may still get in at its relay: it says goodbye there
    function drop() {
      dropped = true
      link.then(goodbye, () => {})
      setTimeout(() => off.abort(), OPEN_MS)
    }
    came.catch(drop)
    return { came, drop, relay }
  }

  async function open(waiting) {
    const mine = ++generation
    if (worked === 'WebSocket') waiting.reverse()
    const going = new Set()
    let timer
    const first = await new Promise((ok, no) => {
      let error
      const next = () => {
        clearTimeout(timer)
        if (!waiting.length) return
        const one = enter(waiting.shift(), mine)
        going.add(one)
        timer = setTimeout(next, BESIDE_MS)
        one.came.then((l) => {
          going.delete(one)
          ok([l, one.relay])
        }, (e) => {
          going.delete(one)
          // the second of two is only told that the ticket is used
          if (!error || (e.final && (!error.final || USED.has(error.final)))) error = e
          if (e.final) waiting.length = 0
          next()
          if (!going.size) no(error)
        })
      }
      next()
    }).finally(() => {
      clearTimeout(timer)
      for (const one of going) one.drop()
    })
    ;[link, home] = first
    worked = link.kind
    if (ended) return leave()
    onState(link.kind)
  }

  function lost(mine, final) {
    if (mine !== generation) return
    link = undefined
    if (ended) return
    if (final) return finish(final)
    again()
  }

  function finish(reason) {
    ended = true
    onEnd(reason)
  }

  async function again() {
    onState('resuming')
    const until = performance.now() + RESUME_MS
    for (let pause = 200; performance.now() < until && !ended; pause = Math.min(pause * 2, 3000)) {
      try {
        await open(ways.filter((w) => w.relay === home).map((w) => ({ ...w, query: new URLSearchParams({ r: resume }) })))
        count.resumed++
        return
      } catch (e) {
        if (e.final) return ended || finish(e.final)
        await wait(pause)
      }
    }
    if (!ended) finish('line')
  }

  function leave() {
    goodbye(link)
  }

  return {
    count,
    // `relay` has a WebTransport address, a WebSocket's or both. `around` is another relay's WebSocket with a ticket of
    // its own, for a browser that does not get to the first. `line` is a bad line played by the relay, for tests
    async connect({ ticket, relay, around }, kind = 'auto', line) {
      ended = false
      const way = (name, relay, ticket) => ({
        name, relay, open: name === 'wt' ? openWebTransport : openWebSocket,
        query: `t=${encodeURIComponent(ticket)}${line ? '&' + line : ''}`,
      })
      ways = [
        relay.wt && way('wt', relay, ticket),
        relay.ws && way('ws', relay, ticket),
        around && way('ws', around, around.ticket),
      ].filter((w) => w && (kind === 'auto' || w.name === kind))
      if (!ways.length) throw new Error('no way to the relay')
      await open([...ways])
    },
    send(data) {
      if (!link?.send(data)) {
        count.notSent++
        return
      }
      count.out++
      count.outBytes += data.length
    },
    close() {
      ended = true
      leave()
    },
    // for tests: lose the link as a network change would
    drop() {
      link?.close()
    },
    get kind() {
      return link?.kind
    },
  }
}
