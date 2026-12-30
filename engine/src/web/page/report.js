// What a fault's report says: the browser, the graphics card, the map and the engine's build. Nothing about the person.

const BROWSERS = [
  ['Edge', /Edg\/([\d.]+)/],
  ['Opera', /OPR\/([\d.]+)/],
  ['Firefox', /Firefox\/([\d.]+)/],
  ['Chrome', /Chrome\/([\d.]+)/],
  ['Safari', /Version\/([\d.]+).*Safari/],
]
const SYSTEMS = [['Windows', /Windows/], ['Mac', /Mac OS/], ['ChromeOS', /CrOS/], ['Android', /Android/], ['Linux', /Linux/]]

export function browser(ua = navigator.userAgent) {
  const [name, found] = BROWSERS.map(([n, re]) => [n, re.exec(ua)]).find(([, m]) => m) ?? ['unknown']
  return { browser: name, version: found?.[1] ?? '', system: SYSTEMS.find(([, re]) => re.test(ua))?.[0] ?? '' }
}

export function card(gl) {
  if (!gl) return ''
  const info = gl.getExtension('WEBGL_debug_renderer_info')
  return String(gl.getParameter(info ? info.UNMASKED_RENDERER_WEBGL : gl.RENDERER) ?? '').slice(0, 200)
}

// The engine quotes what it stumbles over: a line of the config, an address, a file. None of that leaves the browser.
export function harmless(text, secrets = []) {
  let left = String(text ?? '').split('\n')[0]
  for (const s of secrets) if (s) left = left.replaceAll(s, '…')
  return left
    .replace(/\b[a-z][a-z+.-]*:\/\/\S+/gi, '…')
    .replace(/"[^"]*("|$)|`[^`]*(`|$)|(?<!\w)'.*?('(?!\w)|$)/g, '"…"')
    .replace(/password.*/i, 'password …')
    .replace(/\\.*/, '…')
    .replace(/\[?[\da-f]{0,4}(:[\da-f]{0,4}){2,7}(\.\d+){0,3}\]?(:\d+)?/gi, '…')
    .replace(/\d{1,3}(\.\d{1,3}){3}(:\d+)?/g, '…')
    .replace(/[^\s/]*\/\S*/g, '…')
    .replace(/[\w+=-]{24,}/g, '…')
    .slice(0, 300)
}

// A browser that dies says nothing. So each start leaves a mark, and one whose game neither runs nor ended is told at
// the next start. It lies in a database, because that can be made to reach the disk at once; the goodbye lies beside
// it in localStorage, which a page that is being closed can still write.
const LEFT = 'aq-left'
const lockOf = (id) => `aq-starting ${id}`

const asked = (request) => new Promise((ok, no) => {
  request.onsuccess = () => ok(request.result)
  request.onerror = () => no(request.error)
})

async function store(use) {
  const opening = indexedDB.open('aq', 1)
  opening.onupgradeneeded = () => opening.result.createObjectStore('starting')
  const db = await asked(opening)
  try {
    return await use(db.transaction('starting', 'readwrite', { durability: 'strict' }).objectStore('starting'))
  } finally {
    db.close()
  }
}

export function createMark(signal) {
  const id = Math.random().toString(36).slice(2)
  let free
  let gone = false
  const mark = {
    set(report) {
      if (!navigator.locks || gone) return
      if (!free) navigator.locks.request(lockOf(id), () => new Promise((done) => (free = done))).catch(() => {})
      store((marks) => gone || asked(marks.put(report, id))).catch(() => {})
    },
    clear() {
      if (gone) return
      gone = true
      try {
        localStorage[LEFT] = id
      } catch {}
      store((marks) => asked(marks.delete(id))).catch(() => {}).then(() => free?.())
    },
  }
  // a browser may drop a page nobody looks at, and a closed tab is no fault
  const hidden = () => document.hidden && mark.clear()
  document.addEventListener('visibilitychange', hidden, { signal })
  addEventListener('pagehide', mark.clear, { signal })
  return mark
}

/** The report of a start that brought the browser down, once. */
export async function died() {
  if (!navigator.locks) return
  const held = new Set((await navigator.locks.query()).held.map((l) => l.name))
  return store(async (marks) => {
    let last
    for (const id of await asked(marks.getAllKeys())) {
      if (held.has(lockOf(id))) continue
      const report = await asked(marks.get(id))
      await asked(marks.delete(id))
      if (localStorage[LEFT] !== id) last = report
    }
    return last
  }).catch(() => undefined)
}
