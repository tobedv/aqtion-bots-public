// The game's files, by the list that belongs to this client. Names change
// with the content, so what is in the browser's store never goes stale.

import { fits } from './own-sounds.js'

const STORE = 'aq-packs'
// the player's own sounds, put there by the site: lib/own-sounds.ts
const OWN = 'aq-sounds'
const OWN_NAME = /\/aq-own\/(sound\/(?:[\w-]+\/)*[\w-]+\.wav)$/
const QUIET_MS = 10000
const TRY_MS = 60000 // without one new byte

export function createFiles(session, signal) {
  const beside = (name) => new URL(name, import.meta.url).href
  const packBase = new URL(session.packs ?? 'packs/', import.meta.url)
  let list
  let watched // name -> bytes so far
  let whole = 0
  let here = 0 // of these, what the browser had already
  let tell

  function came(name, bytes) {
    if (!watched?.has(name)) return
    watched.set(name, bytes)
    let sum = 0
    for (const n of watched.values()) sum += n
    tell(Math.min(1, sum / whole), { done: sum - here, whole: whole - here })
  }

  // while the site starts anew, its answers are 502 or 504
  const isFinal = (res) => res.status < 500 && res.status !== 429
  const pause = (again) => new Promise((r) => setTimeout(r, Math.min(250 * 2 ** again, 4000))).then(() => signal.throwIfAborted())

  async function retry(go) {
    const start = performance.now()
    for (let again = 0; ; again++) {
      try {
        return await go(again)
      } catch (e) {
        if (signal.aborted || e.final || performance.now() - start > TRY_MS) throw e
      }
      await pause(again)
    }
  }

  // One go at a file from where the last one stopped. A line can drop without a word: then no byte comes.
  async function part(url, data, at, onBytes) {
    const stop = new AbortController()
    const giveUp = () => stop.abort()
    signal.addEventListener('abort', giveUp)
    let quiet = setTimeout(giveUp, QUIET_MS)
    try {
      const res = await fetch(url, { signal: stop.signal, headers: at ? { Range: `bytes=${at}-` } : {} })
      if (!res.ok) throw Object.assign(new Error(`${url}: ${res.status}`), { final: isFinal(res) })
      if (at && res.status !== 206) at = 0
      const reader = res.body.getReader()
      for (;;) {
        const { value, done } = await reader.read()
        if (done) return at
        clearTimeout(quiet)
        quiet = setTimeout(giveUp, QUIET_MS)
        if (at + value.length > data.length) throw Object.assign(new Error(`${url}: longer than it should be`), { final: true })
        data.set(value, at)
        at += value.length
        onBytes(at)
      }
    } finally {
      clearTimeout(quiet)
      signal.removeEventListener('abort', giveUp)
      stop.abort()
    }
  }

  async function read(url, size, onBytes) {
    const data = new Uint8Array(size)
    let at = 0
    let since = performance.now()
    for (let again = 0; ; again++) {
      try {
        await part(url, data, at, (n) => {
          if (n > at) {
            since = performance.now()
            again = 0
          }
          at = n
          onBytes(n)
        })
        if (at === size) return data
      } catch (e) {
        if (signal.aborted || e.final) throw e
      }
      if (performance.now() - since > TRY_MS) throw new Error(`${url}: cut off`)
      await pause(again)
    }
  }

  async function check(data, sum) {
    const got = new Uint8Array(await crypto.subtle.digest('SHA-256', data))
    return Array.from(got, (b) => b.toString(16).padStart(2, '0')).join('') === sum
  }

  // private windows and full disks have no store; the game works without
  const store = globalThis.caches ? caches.open(STORE).catch(() => undefined) : Promise.resolve()

  async function forgetOld() {
    const kept = await store
    if (!kept) return
    const now = new Set(Object.values(list.packs).map((p) => new URL(p.file, packBase).href))
    for (const req of await kept.keys()) if (!now.has(req.url)) await kept.delete(req)
  }

  return {
    get worklet() {
      return beside(list.worklet)
    },
    // the engine with threads and what belongs to it
    get threads() {
      const t = list.threads
      return t && { ...t, worklet: beside(t.worklet), net: beside(t.net) }
    },
    async open() {
      list = await retry(async () => {
        const res = await fetch(beside(session.files), { signal })
        if (!res.ok) throw Object.assign(new Error(`the list of files: ${res.status}`), { final: isFinal(res) })
        return res.json()
      })
      // an engine of its own: replay.js
      if (session.engine) Object.assign(list, list[session.engine])
      forgetOld().catch(() => {})
    },
    has: (name) => Object.hasOwn(list.packs, name),
    async ownSounds() {
      const kept = await globalThis.caches?.open(OWN)
      const asked = (await kept?.keys()) ?? []
      if (!asked.length || !list.sounds) return []
      const res = await fetch(beside(list.sounds), { signal: AbortSignal.any([signal, AbortSignal.timeout(QUIET_MS)]) })
      const table = res.ok ? await res.json() : {}
      const all = await Promise.all(asked.map(async (req) => {
        const name = OWN_NAME.exec(new URL(req.url).pathname)?.[1]
        const had = name && (await kept.match(req))
        return had && { name, data: new Uint8Array(await had.arrayBuffer()) }
      }))
      return all.filter((own) => own && Object.hasOwn(table, own.name) && fits(own.data, table[own.name]))
    },
    watch(names, onPart, { wasmSize } = list) {
      watched = new Map(names.map((name) => [name, 0]))
      here = 0
      whole = names.reduce((sum, name) => sum + (name === 'wasm' ? wasmSize : (list.packs[name]?.size ?? 0)), 0)
      tell = onPart
    },
    async pack(name, onPart) {
      const pack = Object.hasOwn(list.packs, name) ? list.packs[name] : undefined
      if (!pack) throw new Error(`no pack ${name}`)
      const url = new URL(pack.file, packBase).href
      const kept = await store
      const had = await kept?.match(url).catch(() => undefined)
      if (had) {
        const data = new Uint8Array(await had.arrayBuffer())
        if (data.length === pack.size) {
          if (watched?.has(name)) here += pack.size
          came(name, pack.size)
          return data
        }
      }
      const data = await read(url, pack.size, (n) => {
        came(name, n)
        onPart?.(n / pack.size, n)
      })
      if (!(await check(data, pack.sha256))) throw new Error(`${name}: not the file it should be`)
      kept?.put(url, new Response(data)).catch(() => {})
      return data
    },
    async engine(hooks, { engine, wasm: wasmFile, wasmSize } = list) {
      const [{ default: create }, wasm] = await Promise.all([
        // a browser may remember that a module failed under this address
        retry((again) => import(beside(engine) + (again ? `?again=${again}` : ''))),
        read(beside(wasmFile), wasmSize, (n) => came('wasm', n)),
      ])
      return new Promise((resolve, reject) => {
        const instantiateWasm = (info, done) => {
          WebAssembly.instantiate(wasm, info).then((r) => done(r.instance, r.module), reject)
          return {}
        }
        create({ ...hooks, instantiateWasm, mainScriptUrlOrBlob: beside(engine) }).then(resolve, reject)
      })
    },
  }
}
