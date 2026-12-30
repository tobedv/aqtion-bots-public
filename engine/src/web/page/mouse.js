// A test of the mouse: how far the browser says the hand moved, by both of its ways to count, and what the game gets
// of it. Nothing leaves the page.
import { createInput, unadjustedMovement } from './input.js'
import { setting } from './settings.js'

const LENGTH = 10_000
const PIECE = 250 // so long one way of counting, then the other
const SETTLE = 40 // after a change, movements counted the old way may still come
const BIN = 20
const DEG = Math.PI / 180

/** Degrees one count turns the player, as src/client/input.c works it out. */
export function perCount(config, fov = 90) {
  const n = (name, usual) => {
    const v = Number.parseFloat(setting(config, name))
    return Number.isFinite(v) ? v : usual
  }
  const auto = n('m_autosens', 0)
  const s = n('sensitivity', 3) * (auto ? fov / (auto > 90 && auto <= 179 ? auto : 90) : 1)
  return { sensitivity: n('sensitivity', 3), yaw: s * n('m_yaw', 0.022), pitch: s * n('m_pitch', 0.022) }
}

/** Pixels the middle of the picture moves for a degree, in a picture so high (cl_adjustfov 1, fov 90). */
export const perDegree = (height) => (height / 2 / 0.75) * DEG

/**
 * The way the hand went, in counts a second, by each way of counting. `pieces`: { raw, from, to, moves: [[t, x, y]] },
 * one after the other. Neighbours are held against each other, since a hand changes its speed.
 */
export function compare(pieces) {
  const speed = pieces.map((p) => {
    const bins = new Map()
    for (const [t, x, y] of p.moves) {
      if (t < p.from || t >= p.to) continue
      const b = bins.get(Math.floor((t - p.from) / BIN)) ?? [0, 0]
      bins.set(Math.floor((t - p.from) / BIN), [b[0] + x, b[1] + y])
    }
    let way = 0
    for (const [x, y] of bins.values()) way += Math.hypot(x, y)
    return { raw: p.raw, speed: (way / (p.to - p.from)) * 1000 }
  })
  const mean = (raw) => {
    const s = speed.filter((p) => p.raw === raw).map((p) => p.speed)
    return s.length ? s.reduce((a, b) => a + b, 0) / s.length : null
  }
  // each piece against the two around it, when the hand moved in all three
  const logs = []
  for (let i = 1; i < speed.length - 1; i++) {
    const [a, b, c] = speed.slice(i - 1, i + 2)
    if (a.raw === b.raw || c.raw === b.raw || Math.min(a.speed, b.speed, c.speed) < 20) continue
    logs.push((b.raw ? 1 : -1) * Math.log(b.speed / ((a.speed + c.speed) / 2)))
  }
  const out = { raw: mean(true), system: mean(false), ratio: null, margin: null }
  if (logs.length < 8) return out
  const m = logs.reduce((a, b) => a + b, 0) / logs.length
  const sd = Math.sqrt(logs.reduce((a, b) => a + (b - m) ** 2, 0) / (logs.length - 1))
  // neighbours share pieces, so they count for half
  return { ...out, ratio: Math.exp(m), margin: 2 * (sd / Math.sqrt(logs.length / 2)) * Math.exp(m) }
}

const el = (tag, props = {}, ...children) => {
  const e = Object.assign(document.createElement(tag), props)
  e.append(...children)
  return e
}
const round = (n, d = 0) => (n === null ? 'none' : n.toLocaleString('en', { maximumFractionDigits: d, minimumFractionDigits: d }))

/** Shows the test in `element`. `config`: the player's settings. `send(text)`, if any, is asked for by a button. */
export function mouseTest(element, { config = '', send } = {}) {
  const off = new AbortController()
  const { signal } = off
  const turn = perCount(config)
  const start = el('button', { type: 'button', className: 'btn-ghost', textContent: 'Start: 10 seconds' })
  const pad = el('canvas', { tabIndex: -1 })
  const say = el('p', { role: 'status' })
  const table = el('table')
  const buttons = el('p', { hidden: true })
  start.style.justifySelf = 'start'
  pad.style.cssText = 'display:block;width:100%;height:220px;border:1px solid #8886;outline:none;touch-action:none'
  table.style.cssText = 'border-collapse:collapse;margin:1rem 0;width:100%'
  element.append(
    el('p', { textContent: 'Press Start, then draw steady circles with the mouse until it stops. The page has the mouse while it runs; Escape ends it.' }),
    start, el('p'), pad, say, table, buttons,
  )
  const g = pad.getContext('2d')
  let last = ''
  let run

  const row = (name, value) => table.append(el('tr', {}, el('td', { textContent: name }), el('td', { textContent: value })))
  const facts = async () => {
    const times = []
    await new Promise((done) => {
      const tick = (t) => (times.push(t) > 60 ? done() : requestAnimationFrame(tick))
      requestAnimationFrame(tick)
    })
    const gaps = times.slice(1).map((t, i) => t - times[i]).sort((a, b) => a - b)
    return { hertz: 1000 / gaps[gaps.length >> 1] }
  }

  async function go() {
    start.disabled = true
    buttons.hidden = true
    table.replaceChildren()
    say.textContent = 'Getting ready'
    const { hertz } = await facts()
    if (signal.aborted) return
    const stop = new AbortController()
    const lost = AbortSignal.any([signal, stop.signal])
    const input = createInput(pad, () => {}, { signal: lost, onGesture() {}, onClick() {}, onMouse() {}, onPress() {} })
    const pieces = []
    const ages = []
    const seen = [0, 0]
    const given = [0, 0]
    let events = 0
    let turned = 0
    let x = 0
    let y = 0
    let done = false
    const take = () => {
      const [a, b] = input.motion()
      given[0] += a
      given[1] += b
      turned += Math.hypot(a * turn.yaw, b * turn.pitch)
    }
    addEventListener(input.raw ? 'pointerrawupdate' : 'mousemove', (e) => {
      if (!input.locked() || done) return
      seen[0] += e.movementX
      seen[1] += e.movementY
      events++
      pieces.at(-1)?.moves.push([e.timeStamp, e.movementX, e.movementY])
      ages.push(performance.now() - e.timeStamp)
    }, { signal: lost })

    // both ways of counting, by turns; the lock stays
    let both = true
    const change = async (raw) => {
      const before = pieces.at(-1)
      if (before) before.to = Math.min(before.to, performance.now())
      try {
        await pad.requestPointerLock({ unadjustedMovement: raw })
      } catch (e) {
        if (!raw || e.name !== 'NotSupportedError') throw e
        both = false
        await pad.requestPointerLock()
      }
      pieces.push({ raw: raw && both, from: performance.now() + SETTLE, to: Infinity, moves: [] })
    }
    const draw = () => {
      if (done) return
      take()
      const w = (pad.width = pad.clientWidth * devicePixelRatio)
      const h = (pad.height = pad.clientHeight * devicePixelRatio)
      x = given[0] * turn.yaw
      y = given[1] * turn.pitch
      g.strokeStyle = '#8888'
      g.beginPath()
      g.arc(w / 2, h / 2, h / 2.6, 0, 7)
      g.stroke()
      g.strokeStyle = getComputedStyle(pad).color
      g.lineWidth = 2 * devicePixelRatio
      g.beginPath()
      g.moveTo(w / 2, h / 2)
      g.lineTo(w / 2 + Math.sin(x * DEG) * (h / 2.6), h / 2 - Math.cos(x * DEG) * (h / 2.6))
      g.stroke()
      requestAnimationFrame(draw)
    }

    const wait = (ms) => new Promise((r) => setTimeout(r, ms))
    const whole = { from: 0, to: 0 }
    try {
      input.grab(false)
      await change(true)
      pad.focus()
      requestAnimationFrame(draw)
      whole.from = performance.now()
      for (let raw = true; performance.now() - whole.from < LENGTH; ) {
        say.textContent = `Draw circles: ${Math.ceil((LENGTH - (performance.now() - whole.from)) / 1000)} s`
        await wait(PIECE)
        if (!input.locked()) break
        raw = !raw
        if (both) await change(raw)
      }
    } catch (e) {
      say.textContent = `The browser did not give the mouse: ${e.message}`
      stop.abort()
      start.disabled = false
      return
    }
    whole.to = performance.now()
    pieces.at(-1).to = whole.to
    done = true
    take()
    if (input.locked()) document.exitPointerLock()
    stop.abort()
    if (signal.aborted) return
    start.disabled = false
    show({ hertz, both, events, turned, seen, given, ages, x: given[0] * turn.yaw, y: given[1] * turn.pitch, seconds: (whole.to - whole.from) / 1000, ...compare(pieces) })
  }

  function show(r) {
    const height = Math.round(innerHeight * devicePixelRatio)
    const full = Math.round(screen.height * devicePixelRatio)
    const px = perDegree(full) * turn.yaw
    say.textContent = r.events < 50 ? 'The mouse hardly moved. Try again.' : ''
    const verdict = r.margin > 0.1 ? 'too uneven to say, try steadier circles' : Math.abs(r.ratio - 1) <= Math.max(r.margin, 0.03) ? 'the same' : 'they differ'
    const lines = [
      ['Raw counts of the mouse', r.raw === null || !r.both ? 'this browser does not give them' : `${round(r.raw)} a second`],
      ['Movement as the system gives it', `${round(r.system)} a second`],
      ['Raw against system', r.ratio === null ? 'too little movement to say' : `${round(r.ratio, 2)}, give or take ${round(r.margin, 2)}: ${verdict}`],
      ['The game takes', unadjustedMovement ? 'the raw counts' : 'the movement as the system gives it'],
      ['Counts the browser reported, sideways and up or down', `${round(r.seen[0])} and ${round(r.seen[1])}`],
      ['Counts the game received', `${round(r.given[0])} and ${round(r.given[1])}${r.seen[0] === r.given[0] && r.seen[1] === r.given[1] ? ', all of them' : ', not all'}`],
      ['That turns you', `${round(r.turned)}° in all; in the end ${round(r.x, 1)}° sideways and ${round(r.y, 1)}° up or down`],
      ['Your settings', `sensitivity ${turn.sensitivity}, ${round(turn.yaw, 4)}° a count`],
      ['One count moves the picture', `${round(px, 3)} pixels in full screen, ${round((px * height) / full, 3)} in this window`],
      ['Screen', `${Math.round(screen.width * devicePixelRatio)} x ${full}, ${round(r.hertz)} pictures a second, ${document.fullscreenElement || height >= full * 0.97 ? 'full screen' : `this window ${height} high`}`],
      ['Mouse', `${round(r.events / r.seconds)} reports a second, ${round([...r.ages].sort((a, b) => a - b)[r.ages.length >> 1] ?? null, 1)} ms old when they come`],
    ]
    table.replaceChildren()
    for (const [a, b] of lines) row(a, b)
    for (const td of table.querySelectorAll('td')) td.style.cssText = 'padding:.35rem 1rem .35rem 0;border-top:1px solid #8884;vertical-align:top'
    last = lines.map((l) => l.join(': ')).join('\n')
    buttons.hidden = false
  }

  const copy = el('button', { type: 'button', className: 'btn-text', textContent: 'Copy these numbers' })
  copy.addEventListener('click', () => navigator.clipboard.writeText(last).then(() => (copy.textContent = 'Copied'), () => {}), { signal })
  buttons.append(copy)
  if (send) {
    const post = el('button', { type: 'button', className: 'btn-text', textContent: 'Send these numbers' })
    post.style.marginLeft = '1.5rem'
    post.addEventListener('click', async () => {
      post.disabled = true
      say.textContent = (await send(`Mouse test\n${last}\n${navigator.userAgent}`).catch(() => false)) ? 'Sent. Thank you.' : 'It could not be sent. Try again.'
      post.disabled = false
    }, { signal })
    buttons.append(post)
  }
  start.addEventListener('click', go, { signal })

  return () => {
    off.abort()
    if (document.pointerLockElement === pad) document.exitPointerLock()
    element.replaceChildren()
  }
}
