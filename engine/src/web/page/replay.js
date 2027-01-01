// A finished game in the game itself, as a part of a page. The engine plays the game's own recording; the page has the
// clock's buttons, the players and everything written over the picture. It is an engine of its own that can't join a
// game (replay.c), and the one people play with has nothing of this.
//
//   open(element, { files, map, recording, set }, on) -> the picture, once the recording runs
//
// files      the address of the list of files, and `packs` if they are not beside this file
// recording  the file as it is (.mvd2 or packed as .gz)
// set        console variables for the start
// on         progress(0..1), died(text) when the engine stopped by itself

import { createFiles } from './files.js'
import { createLoop } from './loop.js'
import { createSound } from './sound.js'
import { createVideo } from './video.js'

const HOME = '/aq/action'
const ACTIVE = 7
// events of the engine: the picture's size, and whether anybody looks at it
const SIZE = 2
const SHOWN = 3
const START_MS = 30_000
const PLAYERS = 32
const HEAD = 14
// the engine counts a frame when it has read it, the page from 0
const BEHIND = 1
// a picture that stands still is drawn so often again, then the engine rests
const REST = 90
// a jump lands on the frame asked for; while it plays a frame or two may pass before the page looks
const NEAR = 4
const AGAIN_MS = 500
// nothing of the engine's own on the screen, and the whole map known to it, for a look from anywhere
const SET = {
  allow_download: 0, cg_autorecord: 0, cl_indicators: 0, cl_run: 1, cl_noskins: 0, con_notifylines: 0, crosshair: 1, developer: 0, gl_swapinterval: 0, in_grab: 0,
  map_noareas: 1, mvd_wait_delay: 0, mvd_wait_percent: 0, s_volume: 0, scr_chathud: 0, scr_demobar: 0, scr_draw2d: 2, scr_fps: 0, scr_lag_draw: 0,
  scr_showpause: 0, sv_iplimit: 0, sv_novis: 1, ui_open: 0,
}

// What belongs to the eyes is there only while one looks through them: the scope and the crosshair (all that the engine
// writes on the screen) and the gun. How wide one sees then is in replay.c.
export const eyes = (within) => ({ cl_thirdperson: within ? 0 : 1, crosshair: within ? 1 : 0, scr_draw2d: within ? 2 : 0 })

export async function open(element, session, on = {}) {
  const canvas = document.createElement('canvas')
  canvas.style.cssText = 'display:block;width:100%;height:100%'
  element.replaceChildren(canvas)
  const gone = new AbortController()
  const { signal } = gone
  const files = createFiles({ ...session, engine: 'replay' }, signal)
  const sound = createSound(() => files.worklet)
  const video = createVideo(canvas, { drawn() {} }, { desynchronized: false })
  const loop = createLoop(frame, video.busy)
  const log = []
  let engine
  let alive = false
  let ended = false
  let started
  let want = { frame: null, playing: true }
  let asked = 0 // when the engine was last told
  let still = 0

  function stop() {
    if (ended) return
    ended = true
    loop.stop()
    if (alive) {
      try {
        engine._Web_Leave()
      } catch (e) {
        if (e?.name !== 'ExitStatus') console.error(e)
      }
    }
    alive = false
    sound.close()
    gone.abort()
    video.lose()
    engine = undefined
    canvas.remove()
  }

  function died(why) {
    if (ended) return
    stop()
    const text = `${why?.message ?? why ?? 'The game stopped.'}`
    if (started) started.reject(new Error(text))
    else on.died?.(text)
  }

  const time = (f) => `${Math.floor(f / 600)}:${String(Math.floor(f / 10) % 60).padStart(2, '0')}.${f % 10}`

  // The engine takes a word with its next step. Told again only if it did not listen, for pause is a switch.
  function steer() {
    const n = seen()
    if (want.frame !== null && n[0] >= want.frame && n[0] <= want.frame + NEAR) want.frame = null
    const other = (n[1] === 1) === want.playing
    if (want.frame === null && !other) {
      asked = 0
      return
    }
    still = 0
    const t = performance.now()
    if (asked && t - asked < AGAIN_MS) return
    asked = t
    if (want.frame !== null) command(`replay_seek ${time(want.frame)}`)
    if (other) command('replay_pause')
  }

  function frame(draw) {
    if (!alive) return
    if (!started) {
      steer()
      if (!want.playing && still++ > REST) return
    }
    try {
      engine._Web_Frame(draw ? 1 : 0)
    } catch (e) {
      alive = false
      return died(e)
    }
  }

  function command(text) {
    if (!alive) return
    const p = engine.stringToNewUTF8(`${text}\n`)
    engine._Web_Command(p)
    engine._free(p)
  }

  // `player`: whether they are in the picture's frame, and where
  const seen = () => new Float32Array(engine.HEAPU8.buffer, engine._Web_ReplaySeen(), HEAD + 4 * PLAYERS)
  function now() {
    const v = seen()
    return {
      // between the last two frames while it plays, on the last one while it stands
      at: want.frame !== null ? want.frame - BEHIND : v[1] === 1 ? v[0] - BEHIND : v[0] - BEHIND - 1 + v[10],
      eye: [v[2], v[3], v[4]], angles: [v[5], v[6], v[7]], fov: [v[8], v[9]], who: v[11], ammo: v[12] < 0 ? null : [v[12], v[13]],
      player: (slot) => (slot < PLAYERS && v[HEAD + 4 * slot] ? [v[HEAD + 4 * slot + 1], v[HEAD + 4 * slot + 2], v[HEAD + 4 * slot + 3]] : null),
    }
  }

  function fit() {
    const w = Math.round(element.clientWidth * devicePixelRatio)
    const h = Math.round(element.clientHeight * devicePixelRatio)
    if (!w || !h || (canvas.width === w && canvas.height === h)) return
    still = 0
    canvas.width = w
    canvas.height = h
    if (alive) engine._Web_Event(SIZE, w, h, performance.now())
  }

  try {
    await files.open()
    signal.throwIfAborted()
    const packs = ['common', session.map]
    if (files.has('items')) packs.push('items')
    files.watch([...packs, 'wasm'], (part) => !ended && on.progress?.(part))
    const hooks = {
      canvas, sound, video,
      input: { copy() {}, grab() {}, motion: () => [0, 0] },
      print: () => {},
      printErr: () => {},
      onText(text) {
        log.push(text)
        if (log.length > 400) log.splice(0, 200)
      },
      onLeave: () => setTimeout(died),
      onState(state, error) {
        if (state === ACTIVE) started?.resolve()
        else if (state === 1 && error) setTimeout(() => died(error))
      },
      onStopped(text) {
        alive = false
        if (!ended) setTimeout(() => died(text))
      },
      onSend() {},
      fetchMap: () => setTimeout(() => alive && engine._Web_MapFetched(-1)),
    }
    const [made, ...data] = await Promise.all([files.engine(hooks), ...packs.map((name) => files.pack(name))])
    signal.throwIfAborted()
    engine = made
    const { FS } = engine
    const packed = session.recording[0] === 0x1f && session.recording[1] === 0x8b
    const name = packed ? 'game.mvd2.gz' : 'game.mvd2'
    FS.mkdirTree('/aq/baseaq')
    FS.mkdirTree(`${HOME}/demos`)
    FS.chdir('/aq')
    packs.forEach((pack, i) => FS.writeFile(pack === 'common' ? '/aq/baseaq/pak0.pkz' : `${HOME}/${pack}.pkz`, data[i]))
    FS.writeFile(`${HOME}/demos/${name}`, session.recording)
    fit()
    const sized = new ResizeObserver(fit)
    sized.observe(element)
    signal.addEventListener('abort', () => sized.disconnect())
    canvas.addEventListener('webglcontextlost', () => died('The picture was lost.'), { signal })
    const start = Promise.withResolvers()
    started = start
    alive = true
    engine.callMain(Object.entries({ ...SET, ...session.set }).flatMap(([k, v]) => ['+set', k, String(v)]))
    engine._Web_Event(SHOWN, 2, 0, performance.now())
    command(`replay_play -l 0 ${name}`)
    loop.start('raf')
    const late = setTimeout(() => died('The game did not start.'), START_MS)
    await start.promise.finally(() => clearTimeout(late))
    started = undefined
    command('forcemenuoff')
  } catch (e) {
    started = undefined
    stop()
    throw e
  }

  let speed = 1
  // something about the picture changed: it is drawn again also while it stands
  function touch(change) {
    still = 0
    if (alive) change()
  }
  let behind = false
  let flying = false
  const look = () => {
    for (const [name, value] of Object.entries(eyes(!behind && !flying))) set(name, value)
  }
  const sets = {}
  function set(name, value) {
    if (sets[name] === value) return
    sets[name] = value
    touch(() => command(`set ${name} ${value}`))
  }
  return {
    /** To a frame of the recording, ten a second. */
    go(f) {
      want.frame = Math.max(0, Math.round(f)) + BEHIND
      asked = 0
    },
    play(on) {
      if (want.playing !== on) asked = 0
      want.playing = on
    },
    speed(v) {
      if (v !== speed) set('timescale', v)
      speed = v
    },
    /** A slot, -1: nobody. */
    follow: (slot) => touch(() => engine._Web_ReplayFollow(slot)),
    /** Through their eyes, or from behind them. */
    behind(on) {
      behind = on
      look()
    },
    /** A place and angles (up is negative) to look from; null: where the followed player is. */
    fly(at) {
      touch(() => engine._Web_ReplayFly(at ? 1 : 0, ...(at ? [...at.eye, at.pitch, at.yaw] : [0, 0, 0, 0, 0])))
      flying = !!at
      look()
    },
    /** Which slots show through walls, by team. */
    through(red, blue) {
      const bits = (slots) => slots.reduce((b, s) => b | (1 << s), 0) >>> 0
      touch(() => engine._Web_ReplayThrough(bits(red), bits(blue)))
    },
    /** What is known of a player whose own view isn't recorded: four numbers a frame, health, gun, its frame, view. */
    seat(slot, frames) {
      const at = alive && engine._Web_ReplaySeat(slot, frames.length / 4)
      if (at) new Int16Array(engine.HEAPU8.buffer, at, frames.length).set(frames)
    },
    /** 0 to 1. The first time from a click: browsers keep sound off until then. */
    volume(v) {
      sound.wake()
      set('s_volume', v)
    },
    now: () => (alive ? now() : null),
    log,
    command,
    close: stop,
  }
}
