// The engine, the renderer and the network in threads of their own. The page keeps what only a page can do: keys and
// mouse, full screen, sound's switch, saving. It never waits for them, and they never wait for it.
import { WORD } from './shared.js'

const CALL = { command: 0, save: 1, pack: 2, name: 3, leave: 4 }
const PICTURES = 1024
const DIED_MS = 100

/** Whether this page may start threads: the browser, and the two headers of the page. */
export const canThread = () =>
  !!(globalThis.crossOriginIsolated && Atomics.waitAsync && globalThis.OffscreenCanvas && HTMLCanvasElement.prototype.transferControlToOffscreen)

export function createThreads(files, hooks, canvas) {
  let engine
  let at
  let words
  let size
  let alive = false
  let shownPictures = 0
  let busyWas = 0
  const written = new Set()

  // memory that has grown needs a new view; what the old one shows stays right
  const load = (name) => Atomics.load(words, (at >> 2) + WORD[name])
  const store = (name, value) => Atomics.store(words, (at >> 2) + WORD[name], value)
  const wake = () => engine._Web_Wake()
  const call = (type, text) => alive && engine._Web_Call(type, text === undefined ? 0 : engine.stringToNewUTF8(text))

  function waitFor(name, was, ms = DIED_MS) {
    const until = performance.now() + ms
    while (load(name) === was) if (performance.now() > until) return false
    return true
  }

  const sound = createSharedSound()
  function createSharedSound() {
    let ctx
    let module
    let paused = false
    return {
      open(rate) {
        ctx?.close()
        try {
          ctx = new AudioContext({ sampleRate: rate, latencyHint: 'interactive' })
        } catch {
          ctx = undefined
        }
        module = ctx?.audioWorklet.addModule(files.threads.worklet)
        module?.catch(console.error)
        store('soundPlayed', 0)
        store('soundRate', ctx ? ctx.sampleRate : -1)
        wake()
      },
      async ring(ring, frames) {
        const mine = ctx
        await module
        if (ctx !== mine || !mine) return
        const node = new AudioWorkletNode(mine, 'shared', {
          numberOfInputs: 0,
          outputChannelCount: [2],
          processorOptions: { buffer: engine.wasmMemory.buffer, ring, frames, played: (at >> 2) + WORD.soundPlayed },
        })
        node.connect(mine.destination)
      },
      pause(now) {
        paused = now
        if (paused) ctx?.suspend()
        else ctx?.resume()
      },
      wake() {
        if (ctx?.state === 'suspended' && !paused) ctx.resume()
      },
      close() {
        ctx?.close()
        ctx = undefined
      },
    }
  }

  let started
  let card = ''
  const said = {
    onCanvasWanted(m, worker) {
      const off = canvas.transferControlToOffscreen()
      worker.postMessage({ aqCanvas: off }, [off])
    },
    onCard: ({ text }) => (card = text),
    onPictureLost: () => hooks.onPictureLost(),
    onStarted: () => started(),
    onSaved: () => alive && hooks.onSaved(engine.UTF8ToString(load('savedText'))),
    onText: ({ text }) => hooks.onText(text),
    onLeave: () => hooks.onLeave(),
    onState: ({ a, text }) => hooks.onState(a, text),
    onStopped: ({ text }) => {
      alive = false
      hooks.onStopped(text)
    },
    fetchMap: ({ text }) => hooks.fetchMap(text),
    onGrab: ({ a }) => hooks.input.grab(!!a),
    onCopy: ({ text }) => hooks.input.copy(text),
    onSoundOpen: ({ a }) => sound.open(a),
    onSoundRing: ({ a, b }) => sound.ring(a, b),
    onSoundClose: () => sound.close(),
    onSoundPause: ({ a }) => sound.pause(!!a),
  }

  return {
    threads: true,
    sound,
    async load() {
      engine = await files.engine({ print: hooks.print, printErr: hooks.printErr }, files.threads)
      at = engine._Web_Shared()
      words = new Int32Array(engine.wasmMemory.buffer)
      for (const worker of engine.PThread.unusedWorkers) {
        worker.addEventListener('message', ({ data }) => data.aq && said[data.aq](data, worker))
        worker.addEventListener('error', (e) => {
          alive = false
          hooks.onFault(e.error ?? new Error(e.message))
        })
      }
    },
    get files() {
      return engine.FS
    },
    has: (path) => written.has(path),
    wrote: (path) => written.add(path),
    async start(args) {
      const running = new Promise((ok) => (started = ok))
      store('width', size[0])
      store('height', size[1])
      store('dpiScale', Math.max(1, Math.min(10, Math.floor(devicePixelRatio + 0.5))))
      alive = true
      engine.callMain(args)
      await running
    },
    resize(width, height) {
      size = [width, height]
      if (!alive) return
      store('width', width)
      store('height', height)
    },
    event: (type, a, b, time) => engine._Web_Event(type, a, b, time),
    motion: (dx, dy, time) => alive && engine._Web_Motion(dx, dy, time),
    command: (text) => call(CALL.command, text + '\n'),
    addPack: (path) => call(CALL.pack, path),
    setName: (name) => call(CALL.name, name),
    mapProgress: (percent, bytes) => engine._Web_MapProgress(percent, bytes),
    mapFetched: (result) => engine._Web_MapFetched(result),
    save: () => call(CALL.save),
    saved: () => engine.UTF8ToString(load('savedText')),
    // for the end, when no message would come any more
    saveNow() {
      const was = load('saved')
      if (!call(CALL.save) || !waitFor('saved', was)) throw new Error('the engine does not answer')
      return engine.UTF8ToString(load('savedText'))
    },
    leave() {
      if (call(CALL.leave)) waitFor('stopped', 0)
      alive = false
    },
    close() {
      alive = false
      engine?.PThread.terminateAllThreads()
      sound.close()
      engine = words = undefined
    },
    get card() {
      return card
    },
    loop(withScreen, most) {
      store('pause', most ? Math.round(1e6 / most) : 0)
      store('withScreen', withScreen ? 1 : 0)
      wake()
    },
    // the pictures drawn since the last call: when, and the newest input in each
    pictures(each) {
      const now = load('pictures')
      const drawn = new Float64Array(engine.wasmMemory.buffer, load('drawn'), PICTURES * 2)
      for (let n = Math.max(shownPictures, now - PICTURES + 1); n < now; n++) each(drawn[(n % PICTURES) * 2], drawn[(n % PICTURES) * 2 + 1])
      shownPictures = now
    },
    // ms the engine has worked since the last call
    worked() {
      const now = load('busy')
      const ms = ((now - busyWas) | 0) / 1000
      busyWas = now
      return ms
    },
    /** The same as createNet (net.js), in a worker that shares the engine's memory. */
    createNet({ onState, onEnd }) {
      const worker = new Worker(files.threads.net, { type: 'module' })
      let answer
      let kind
      let count = { in: 0, out: 0, inBytes: 0, outBytes: 0, notSent: 0, resumed: 0 }
      worker.onerror = (e) => hooks.onFault(new Error(`network: ${e.message}`))
      worker.onmessage = ({ data }) => {
        if ('count' in data) ({ count, kind } = data)
        if ('state' in data) onState(data.state)
        if ('end' in data) onEnd(data.end)
        if ('connected' in data) answer?.(data)
      }
      worker.postMessage({ do: 'start', memory: engine.wasmMemory, at })
      return {
        worker,
        async connect(...args) {
          const a = await new Promise((ok) => {
            answer = ok
            worker.postMessage({ do: 'connect', args })
          })
          if (!a.connected) throw Object.assign(new Error(a.message), { final: a.final })
        },
        close() {
          worker.postMessage({ do: 'close' })
          // a page that goes away takes the worker with it: the goodbye has to be out by then
          waitFor('netLeft', 0, 50)
          setTimeout(() => worker.terminate(), 1000)
        },
        drop: () => worker.postMessage({ do: 'drop' }),
        get kind() {
          return kind
        },
        get count() {
          return count
        },
      }
    },
    // for tests: the engine may be changing it
    cvar(name) {
      const p = engine.stringToNewUTF8(name)
      const value = engine.UTF8ToString(engine._Web_Cvar(p))
      engine._free(p)
      return value
    },
    get module() {
      return engine
    },
  }
}
