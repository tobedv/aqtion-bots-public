// AQ in a part of a page. The page around it owns the address, the back
// button and what stands there before and after; everything between is here.
//
//   mount(element, session, on)  loads the game into memory
//   enter()                      inside the click: screen, mouse, sound, in
//   unmount()                    leaves and frees everything
//
// session  what the site answers for a game: client, files, code, map,
//          name, team (the side to join once in, '1' or '2'), settings { config, choices }, and packs, the address of the packs
//          if they are not beside this file
// on       progress(0..1, { done, whole } bytes to fetch), state(name), ticket() -> a fresh answer of the
//          site, settings({ config, choices }), end({ why, text, report }), died({ why, text, report }) while
//          loading, if the browser went down at the last start; `report` is there only for a fault
//
// With the choice `threads`, and on a page that may have them, the game runs in threads of its own (threads.js), else
// on the page's (here.js).

import { DIED, FAULT, FULL_NOW, LEFT, NO_PICTURE, OLD, PICTURE, ofEngine, ofRelay, refusal } from './ended.js'
import { createFiles } from './files.js'
import { createHere } from './here.js'
import { createInput } from './input.js'
import { createLoop, LOOP_NAMES } from './loop.js'
import { createNet } from './net.js'
import { browser, card, createMark, died, harmless } from './report.js'
import { createScreen, KEY_NAME } from './screen.js'
import { broughtBy, onlyTheirs, plain, setting, settingsOf } from './settings.js'
import { createSound } from './sound.js'
import { createStats } from './stats.js'
import { canThread, createThreads } from './threads.js'
import { createVideo } from './video.js'

const HOME = '/aq/action'
// how long it says that it did not get the direct way
const ROUND_MS = 10_000
// WEB_PEER in inc/system/web.h: the engine wants an address, the relay knows the real one
const PEER = '192.0.2.1:27910'
const STATE = { disconnected: 1, connected: 4, active: 7 }
const ANSWER_MS = 12_000
// longer than the relay keeps the place of a lost connection: up to 15 s to notice the loss, then 30 s
const FULL_MS = 47_000
const SAVE_MS = 2_000
// a browser that has shown the first map this long will not die of it
const SETTLED_MS = 15_000
const FINE = 'link models/weapons aq2pro/models/weapons;link models/objects/gibs aq2pro/models/objects/gibs'
// the skies of the add-on by the names a key can ask for: `sky NAME`, or its own `sky_blue`
const SKIES = {
  stars: 'stars', bluesky: 'blue', storm: 'storm', g_night: 'night', dawn: 'dawn', cloudy: 'cloudy', montana: 'mount', arcn: 'arctic', b: 'dark',
  city1a: 'descity', hk: 'urban', love1: 'citylake', wanger2: 'sunseta', mjcsky: 'forest', wtime: 'redsky',
}
export const CHOICES = { screen: 'full', frames: 'free', maxfps: 250, numbers: false, fine: false, threads: false }

// without what the game's list of a player's data cannot hold, and its 15 letters
const gameName = (name) => (name ?? '').replace(/["\\;]|[^ -~]/g, '').trim().slice(0, 15).trim()

let current

export function mount(element, session, on) {
  unmount()
  current = createGame(element, session, on)
}
export const enter = () => current?.enter()
export function unmount() {
  current?.leave()
  current = undefined
}

// not in the client for the site, which is made from site.js
export const inside = () => current

const STYLE = `
.aq { position: relative; width: 100%; height: 100%; background: #000; overflow: hidden; color: #d8dcdf; font: 15px/1.45 system-ui, sans-serif }
.aq canvas { display: block; width: 100%; height: 100%; outline: none }
.aq [hidden] { display: none !important }
.aq-bar { position: absolute; right: .75rem; bottom: 5.5rem; display: flex; align-items: center; gap: 1rem }
.aq-hint { position: absolute; left: 50%; top: 74%; transform: translate(-50%, -50%); background: #191c1fe6; padding: .6rem 1.4rem; border-radius: 4px; font-size: 20px; font-weight: 600; pointer-events: none }
.aq-bar button { font: inherit; font-weight: 600; padding: .5rem 1.4rem; border: 0; border-radius: 4px; background: #d8dcdf; color: #101214; cursor: pointer }
.aq-bar button:focus-visible { outline: 2px solid #fff; outline-offset: 2px }
.aq-note { position: absolute; left: 50%; bottom: 12vh; transform: translateX(-50%); background: #191c1fe6; padding: .5rem 1rem; border-radius: 4px; pointer-events: none }
.aq-stats { position: absolute; right: .5rem; top: 45%; margin: 0; font: 12px/1.35 ui-monospace, monospace; background: #000a; padding: .4rem .6rem; pointer-events: none }
`

function build(element) {
  const root = document.createElement('div')
  root.className = 'aq'
  root.innerHTML = `<style>${STYLE}</style><canvas tabindex="0"></canvas><pre class="aq-stats" hidden></pre>
<div class="aq-hint" hidden>Click to play</div>
<div class="aq-bar" hidden><button type="button" title="${KEY_NAME}"></button></div><div class="aq-note" role="status" hidden></div>`
  element.replaceChildren(root)
  const [, canvas, numbers, hint, bar, note] = root.children
  return { root, canvas, numbers, hint, bar, note, button: bar.children[0] }
}

// Every way out of a game ends in end(result): quit, disconnect, a kick, a
// lost line, a fault. The page's own way out is leave(), which tells it nothing.
function createGame(element, session, on) {
  const ui = build(element)
  const { root, canvas } = ui
  const choices = { ...CHOICES, ...session.settings?.choices }
  const test = session.test ?? {}
  const gone = new AbortController()
  const { signal } = gone
  const mark = createMark(signal)
  const secrets = [session.name, session.code]
  const log = []
  const timers = []
  let threads = choices.threads && canThread()
  let engine
  let ready = false // loaded, enter() can start it
  let entered = false
  let alive = false // the engine can be called
  let ended = false
  let state
  let lostMap
  let side // to join as soon as the game shows
  let settled
  let answer
  let config = session.settings?.config ?? ''
  let doing = '' // the lines of the config that are no settings
  let builtIn // the game's own lines in a saved config
  let sent
  let seen = '' // the graphics card
  let sky = 'default'

  const files = createFiles(session, signal)
  const post = (type, a, b, time) => alive && engine.event(type, a, b, time)
  const pageSound = createSound(() => files.worklet)
  const sound = () => engine?.sound ?? pageSound
  const input = createInput(canvas, post, {
    signal,
    hasEscape: () => screen.hasEscape(),
    onGesture: () => sound().wake(),
    onClick: () => screen.clicked(),
    onMouse: showBar,
    onPress: () => loop.press(),
    onMove() {
      if (!threads || !alive) return
      const [x, y] = input.motion()
      if (x || y) engine.motion(x, y, input.newest())
    },
  })
  const stats = createStats(input.newest, signal)
  const video = createVideo(canvas, stats, { desynchronized: test.desync !== false })
  let loop = createLoop(frame, video.busy, () => alive && +engine.cvar('cl_maxfps'))
  const screen = createScreen(root, {
    signal,
    onChange: showBar,
    onChosen(full) {
      choices.screen = full ? 'full' : 'window'
      tellSettings()
    },
  })
  const line = {
    onPacket(data) {
      test.onPacket?.(data.length)
      if (alive && engine.packet(data)) loop.packet()
    },
    onState(kind) {
      if (ended) return
      const lost = kind === 'resuming'
      note(lost ? 'Lost the connection, trying again' : '')
      if (lost || state === 'resuming') say(lost ? 'resuming' : 'playing')
    },
    onEnd: (reason) => end(ofRelay(reason)),
  }
  let net = createNet(line)

  function say(next) {
    if (next === state) return
    state = next
    on.state?.(next)
  }

  function note(text) {
    ui.note.hidden = !text
    ui.note.textContent = text ?? ''
  }

  function fault(e) {
    if (e?.name !== 'ExitStatus') console.error(e)
    alive = false
    end({ ...(hasPicture() ? FAULT : NO_PICTURE), detail: `${e?.name}: ${e?.message}` })
  }
  const hasPicture = () => !!(threads ? engine?.card : video.gl)

  function frame(draw) {
    if (!alive) return
    const t = performance.now()
    try {
      engine.frame(draw)
    } catch (e) {
      return fault(e)
    }
    const ms = performance.now() - t
    stats.ran(ms)
    test.onFrame?.(t, ms, draw)
  }

  const command = (text) => alive && engine.command(text)
  const savedConfig = () => engine.saveNow(`${HOME}/configs/config.cfg`)

  function tellSettings() {
    const now = JSON.stringify([config, choices])
    if (now === sent) return
    sent = now
    on.settings?.({ config, choices: { ...choices } })
  }

  function save(now = false) {
    if (!alive || !builtIn) return // the first one is what the start brought
    if (threads && !now) return engine.save() // and onSaved, when it is written
    try {
      keep(savedConfig())
    } catch (e) {
      console.error(e)
    }
  }

  function keep(saved) {
    if (!builtIn) return
    config = onlyTheirs(config, saved, builtIn) + doing
    tellSettings()
    const next = setting(config, 'cl_sky') || 'default'
    if (next !== sky) showSky(next)
  }

  // the add-on's other skies are large, so each comes when it is chosen
  async function showSky(name) {
    sky = name
    if (setting(config, 'aq2pro') !== '1' || !files.has(`sky-${name}`)) return
    await joinPack(`sky-${name}`).then(() => command('#check_sky'), console.error)
  }

  const about = () => ({ ...browser(), card: seen, map: session.map, engine: session.engine, state })

  function end({ detail, ...result }) {
    const report = about()
    if (!stop()) return
    if (!['fault', 'picture'].includes(result.why)) return on.end?.(result)
    const error = harmless(detail, [...secrets, ...secrets.map(gameName)])
    on.end?.({ ...result, report: { ...report, why: result.why, error } })
  }
  // out of a call that comes from inside the engine
  const endSoon = (result) => setTimeout(() => end(result))

  function stop() {
    if (ended) return false
    ended = true
    clearTimeout(answer)
    timers.forEach(clearInterval)
    loop.stop()
    save(true)
    if (alive) engine.leave()
    alive = false
    net.close()
    sound().close()
    engine?.close()
    input.free()
    screen.leave()
    gone.abort()
    mark.clear()
    video.lose()
    engine = undefined
    root.remove()
    return true
  }

  function showBar() {
    ui.bar.hidden = ended || !alive || input.locked()
    ui.hint.hidden = ended || !alive || !input.missing()
    ui.button.hidden = !screen.can
    ui.button.textContent = screen.isFull() ? 'Window' : 'Full screen'
  }

  // before the engine starts: it finds the pack by itself
  async function layPack(name) {
    const data = await files.pack(name)
    if (!ended) writePack(`${HOME}/${name}.pkz`, data)
  }

  function writePack(path, data) {
    engine.files.writeFile(path, data)
    engine.wrote?.(path)
  }

  // while it runs
  async function joinPack(name) {
    const path = `${HOME}/${name}.pkz`
    if (ended || engine.has(path)) return
    await layPack(name)
    if (alive) engine.addPack(path)
  }

  async function mountMap(name, onPart) {
    if (engine.has(`${HOME}/${name}.pkz`)) return
    const pack = await files.pack(name, onPart)
    if (!ended) writePack(`${HOME}/${name}.pkz`, pack)
  }

  const hooks = {
    canvas,
    sound: pageSound,
    input,
    video,
    print: console.log,
    printErr: console.warn,
    onText(text) {
      log.push(text)
      if (log.length > 5000) log.splice(0, 1000)
      const no = answer && refusal(text)
      if (no) endSoon(no)
    },
    onLeave: () => endSoon(LEFT),
    onState(now, error) {
      if (ended) return
      if (now === STATE.disconnected) {
        const said = ofEngine(error, log.join('').trimEnd().split('\n').slice(-6), lostMap)
        // without a link the engine blames the server
        return endSoon(state === 'resuming' && said === ofRelay('silent') ? ofRelay('line') : said)
      }
      clearTimeout(answer)
      answer = now < STATE.connected ? setTimeout(() => end(ofRelay('silent')), ANSWER_MS) : undefined
      if (now === STATE.active) {
        say('playing')
        joinSide()
        clearTimeout(settled)
        timers.push((settled = setTimeout(mark.clear, SETTLED_MS)))
      }
    },
    onStopped(text) {
      alive = false
      if (!ended) endSoon(text ? { ...(hasPicture() ? FAULT : NO_PICTURE), detail: text } : LEFT)
    },
    onSend: (data) => net.send(data),
    onSaved: keep,
    onFault: fault,
    onPictureLost: () => endSoon(PICTURE),
    fetchMap(name) {
      mountMap(name, (part, bytes) => alive && engine.mapProgress(Math.floor(part * 100), bytes)).then(
        () => alive && engine.mapFetched(1),
        () => {
          lostMap = name
          if (alive) engine.mapFetched(-1)
        },
      )
    },
  }

  async function load() {
    say('loading')
    died().then((report) => report && !ended && on.died?.({ ...DIED, report: { ...report, why: DIED.why, error: '' } }), console.error)
    await files.open()
    if (ended) return
    doing = plain(config)
    if (doing) doing += '\n'
    const addOn = setting(config, 'aq2pro') === '1'
    sky = setting(config, 'cl_sky') || 'default'
    threads = threads && !!files.threads
    const packs = ['common', session.map]
    if (files.has('items')) packs.push('items')
    if (addOn) packs.push('aq2pro')
    if (addOn && files.has(`sky-${sky}`)) packs.push(`sky-${sky}`)
    files.watch([...packs, 'wasm'], (part, bytes) => !ended && on.progress?.(part, bytes), threads ? files.threads : undefined)
    const made = threads ? createThreads(files, hooks, canvas) : createHere(files, hooks)
    const [, own, ...data] = await Promise.all([
      made.load(),
      files.ownSounds().catch(() => []),
      ...packs.map((name) => files.pack(name)),
    ])
    if (ended) return made.close()
    engine = made

    const FS = engine.files
    FS.mkdirTree('/aq/baseaq')
    FS.mkdirTree(HOME)
    FS.chdir('/aq')
    packs.forEach((name, i) => writePack(name === 'common' ? '/aq/baseaq/pak0.pkz' : `${HOME}/${name}.pkz`, data[i]))
    // loose files of the game's folder come before the common pack
    for (const { name, data } of own) {
      FS.mkdirTree(`${HOME}/${name.slice(0, name.lastIndexOf('/'))}`)
      FS.writeFile(`${HOME}/${name}`, data)
    }
    FS.writeFile(`${HOME}/config.cfg`, settingsOf(config))
    FS.writeFile(`${HOME}/postinit.cfg`, `if 1 isin \${aq2pro} then exec pro.cfg\n${doing}`)
    ready = true
    say('ready')
    if (entered) begin()
  }

  function fit() {
    const size = [Math.round(root.clientWidth * devicePixelRatio), Math.round(root.clientHeight * devicePixelRatio)]
    // the render thread has the canvas and changes its size between two pictures
    if (threads) engine.resize(...size)
    else [canvas.width, canvas.height] = size
    return size
  }

  async function start() {
    fit()
    const sized = new ResizeObserver(() => input.resize(...fit()))
    sized.observe(root)
    signal.addEventListener('abort', () => sized.disconnect())

    const extra = Object.entries(test.set ?? {}).flatMap(([name, value]) => ['+set', name, value])
    alive = true
    mark.set(about())
    if (!threads) canvas.addEventListener('webglcontextlost', () => endSoon(PICTURE), { signal })
    try {
      await engine.start([
        '+set', 'allow_download', '1',
        // every command in a packet of its own, cl_maxfps of them a second: the server moves a player when a packet
        // comes, so held back ones make a steady run uneven to others, and the network graph jumps by their age
        '+set', 'cl_maxpackets', '0',
        '+set', 'cl_instantpacket', '1',
        '+set', 'cl_timeout', '30',
        '+set', 'net_maxmsglen', '1100',
        // the server then knows a player by the port, which the relay keeps; else by one of 256 numbers, which two
        // players of one house may share
        '+set', 'qport', '0',
        ...extra,
      ])
    } catch (e) {
      fault(e)
    }
    if (ended || !alive) return false
    seen = threads ? engine.card.slice(0, 200) : card(video.gl)
    mark.set(about())
    builtIn = broughtBy(config, threads ? engine.saved() : savedConfig())
    input.active()
    canvas.focus()
    startLoop(choices.frames)
    showBar()
    ui.numbers.hidden = !choices.numbers
    timers.push(setInterval(save, SAVE_MS), setInterval(showStats, 1000), setTimeout(later, 3000))
    return true
  }

  // what the first moments can do without, one after the other: radio and taunts, the add-on's finer gun models if
  // the player wants them (seen from the next map on), then the rest
  async function later() {
    const wanted = [['voices'], ['more']]
    if (setting(config, 'aq2pro') === '1') {
      if (choices.fine) wanted.splice(1, 0, ['fine', FINE])
      const asked = [...config.matchAll(/\bsky(?:_| +)(\w+)/g)].map((m) => `sky-${SKIES[m[1].toLowerCase()] ?? m[1].toLowerCase()}`)
      wanted.push(...[...new Set(asked)].map((name) => [name]))
    }
    for (const [name, then] of wanted) {
      if (!alive || !files.has(name)) continue
      try {
        await joinPack(name)
        if (then && alive) command(then)
      } catch (e) {
        console.error(e)
      }
    }
  }

  async function begin() {
    if (!(await start())) return
    if (test.alone) return
    say('connecting')
    await join()
  }

  async function join(again) {
    note('Connecting')
    let fresh
    try {
      fresh = await on.ticket()
    } catch (e) {
      console.error(e)
      return end({ why: 'ticket', text: e?.message || ofRelay('unreachable').text })
    }
    if (ended) return
    if (fresh.client !== session.client) return end(OLD)
    secrets.push(fresh.name, fresh.code, fresh.ticket, ...(fresh.around ? [fresh.around.ticket] : []))
    if (threads && !again) net = engine.createNet(line)
    try {
      await net.connect(fresh, test.transport, test.line)
    } catch (e) {
      console.error(e)
      if (ended) return
      if (e.final !== 'full' || again) return end(ofRelay(e.final ?? 'unreachable'))
      note(FULL_NOW)
      await new Promise((ok) => setTimeout(ok, FULL_MS))
      if (!ended) return join(true)
    }
    if (ended) return net.close()
    const round = fresh.around && !fresh.relay.ws && net.kind === 'WebSocket' ? fresh.around.text : ''
    note(round)
    if (round) setTimeout(() => ui.note.textContent === round && note(''), ROUND_MS)
    side = fresh.team
    setName(fresh.name ?? session.name)
    if (/^[\w-]+$/.test(fresh.code ?? '')) command(`set aqtoken ${fresh.code} u`)
    command(`connect ${PEER}`)
  }

  // once: whoever leaves their side later, or changes it, meant to. The game may have its team menu up by
  // then: `inven` would only close it, so `putaway` comes first, and it opens the weapons
  function joinSide() {
    if (side === '1' || side === '2') command(`cmd team ${side};cmd putaway;cmd inven`)
    side = undefined
  }

  function setName(name) {
    const fits = gameName(name)
    if (fits) engine.setName(fits)
  }

  function startLoop(mode) {
    stats.drawnWithScreen(mode !== 'free')
    if (threads) {
      loop = threadLoop(mode)
      engine.loop(mode !== 'free', choices.maxfps)
    } else loop.start(mode, choices.maxfps)
  }

  // the engine sees to its own pace: a key or a packet wakes it
  const threadLoop = (mode) => ({ mode, stop() {}, packet() {}, press() {} })

  function takeStats() {
    if (!threads) return stats.take()
    engine.pictures(stats.drawn)
    stats.ran(engine.worked())
    // the pictures come here in bundles: too late to say which one the browser took
    const { takenAgeMs, ...s } = stats.take()
    return s
  }

  function showStats() {
    if (ui.numbers.hidden) return
    const s = takeStats()
    ui.numbers.textContent =
      `${LOOP_NAMES[loop.mode]}${threads ? ', in threads' : ''}\n${s.fps} drawn/s, screen ${s.refresh}/s\n` +
      `frame ${s.frameMs.median} ms, 99% ${s.frameMs.p99}\nmouse age ${s.inputAgeMs.mean} ms when drawn${s.takenAgeMs ? `, ${s.takenAgeMs.mean} when taken` : ''}\n` +
      `${net.kind ?? 'no connection'}  in ${net.count.in} out ${net.count.out}  busy ${Math.round(s.busy * 100)}%`
  }

  ui.button.addEventListener('click', () => {
    screen.toggle()
    canvas.focus()
  })
  addEventListener('keydown', (e) => {
    if (!alive || e.code !== 'Enter' || !e.altKey) return
    e.preventDefault()
    e.stopImmediatePropagation()
    if (!e.repeat) screen.toggle()
  }, { capture: true, signal })

  load().catch((e) => {
    console.error(e)
    end({ why: 'fault', text: 'The game could not be loaded. Check the connection and try again.', detail: `${e?.name}: ${e?.message}` })
  })

  return {
    enter() {
      if (entered || ended) return
      entered = true
      // while the click still counts
      input.hold()
      if (choices.screen === 'full') screen.enter()
      // the page draws once first and can say that the game starts: without threads the engine holds it up
      if (ready) requestAnimationFrame(() => setTimeout(() => ended || begin()))
    },
    leave: stop,
    // for the test page
    end, command, startLoop, takeStats, stats, video, input, log, frame, mountMap, save, screen, ui, choices, joinPack,
    get loop() {
      return loop
    },
    get net() {
      return net
    },
    get threads() {
      return threads
    },
    get engine() {
      return engine?.module
    },
    get state() {
      return state
    },
    cvar: (name) => engine.cvar(name),
  }
}
