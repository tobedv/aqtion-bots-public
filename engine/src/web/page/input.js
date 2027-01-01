// Key numbers of inc/client/keys.h, by place on the keyboard and not by letter
const KEYS = {
  Backspace: 8, Tab: 9, Enter: 13, Pause: 19, Escape: 27, Space: 32, Delete: 127,
  ArrowUp: 128, ArrowDown: 129, ArrowLeft: 130, ArrowRight: 131,
  Insert: 147, PageDown: 148, PageUp: 149, Home: 150, End: 151, IntlBackslash: 152,
  NumLock: 153, CapsLock: 154, ScrollLock: 155, MetaLeft: 156, MetaRight: 157, ContextMenu: 158, PrintScreen: 159,
  Numpad7: 160, Numpad8: 161, Numpad9: 162, Numpad4: 163, Numpad5: 164, Numpad6: 165, Numpad1: 166, Numpad2: 167,
  Numpad3: 168, NumpadEnter: 169, Numpad0: 170, NumpadDecimal: 171, NumpadDivide: 172, NumpadSubtract: 173,
  NumpadAdd: 174, NumpadMultiply: 175,
  AltLeft: 180, AltRight: 181, ControlLeft: 182, ControlRight: 183, ShiftLeft: 184, ShiftRight: 185,
}
for (const [code, char] of Object.entries({
  Minus: '-', Equal: '=', BracketLeft: '[', BracketRight: ']', Backslash: '\\', Semicolon: ';',
  Quote: "'", Backquote: '`', Comma: ',', Period: '.', Slash: '/',
})) KEYS[code] = char.charCodeAt(0)
for (let i = 0; i < 26; i++) KEYS['Key' + String.fromCharCode(65 + i)] = 97 + i
for (let i = 0; i < 10; i++) KEYS['Digit' + i] = 48 + i
for (let i = 1; i <= 12; i++) KEYS['F' + i] = 134 + i

const BUTTONS = [200, 202, 201, 203, 204]
const WHEEL = { down: 210, up: 211, right: 212, left: 213 }
// The same hand has to turn the player as far as in the game on a computer, which takes the mouse's own counts on Windows
// and Linux, and the system's movement on a Mac.
export const unadjustedMovement = !/^Mac/.test(navigator.platform)
// nobody presses Escape this soon after the mouse is caught: then it was the browser
const BROWSER_MS = 500
const EV = { key: 0, mouse: 1, size: 2, active: 3 }

// `post(type, a, b, time)` puts an event into the engine's queue
export function createInput(canvas, post, { signal, hasEscape = () => false, onGesture, onClick, onMouse, onPress, onMove }) {
  let wanted = false // by the engine
  let holding = false // from the click that starts the game until the engine wants it
  let asking = false
  let caught = 0
  let x = 0
  let y = 0
  let newest = 0
  let moves = 0
  const held = new Set()
  const locked = () => document.pointerLockElement === canvas

  // One request at a time: at a second one Chrome takes the mouse away again.
  async function lock() {
    if (asking || locked()) return
    asking = true
    try {
      await canvas.requestPointerLock({ unadjustedMovement })
    } catch (e) {
      // no raw input here (older browsers), or no fresh click: try once more plainly
      if (e.name === 'NotSupportedError') await canvas.requestPointerLock()?.catch?.(() => {})
    }
    asking = false
    if (!wanted && !holding && locked()) document.exitPointerLock()
    onMouse()
  }

  function key(code, down, time) {
    if (down) held.add(code)
    else held.delete(code)
    post(EV.key, code, down ? 1 : 0, time)
    onPress()
  }

  function move(e) {
    if (!locked()) return
    x += e.movementX
    y += e.movementY
    newest = e.timeStamp
    moves++
    onMove?.()
  }

  const raw = 'onpointerrawupdate' in window
  addEventListener(raw ? 'pointerrawupdate' : 'mousemove', move, { signal })

  canvas.addEventListener('mousemove', (e) => {
    if (locked()) return
    const r = devicePixelRatio
    post(EV.mouse, e.offsetX * r, e.offsetY * r, e.timeStamp)
  }, { signal })
  canvas.addEventListener('mousedown', (e) => {
    onGesture()
    canvas.focus()
    e.preventDefault()
    if (wanted && !locked()) {
      lock()
      onClick()
      return
    }
    if (e.button in BUTTONS) key(BUTTONS[e.button], true, e.timeStamp)
  }, { signal })
  addEventListener('mouseup', (e) => {
    if (e.button in BUTTONS && held.has(BUTTONS[e.button])) key(BUTTONS[e.button], false, e.timeStamp)
  }, { signal })
  canvas.addEventListener('wheel', (e) => {
    e.preventDefault()
    const k = e.deltaY ? (e.deltaY > 0 ? WHEEL.down : WHEEL.up) : e.deltaX > 0 ? WHEEL.right : WHEEL.left
    key(k, true, e.timeStamp)
    key(k, false, e.timeStamp)
  }, { passive: false, signal })
  canvas.addEventListener('contextmenu', (e) => e.preventDefault(), { signal })
  canvas.addEventListener('keydown', (e) => {
    onGesture()
    if (!(e.code in KEYS) || (e.metaKey && e.code !== 'MetaLeft' && e.code !== 'MetaRight')) return
    e.preventDefault()
    key(KEYS[e.code], true, e.timeStamp)
  }, { signal })
  addEventListener('keyup', (e) => {
    if (held.has(KEYS[e.code])) key(KEYS[e.code], false, e.timeStamp)
  }, { signal })
  document.addEventListener('pointerlockchange', () => {
    onMouse()
    const now = performance.now()
    if (locked()) {
      caught = now
      return
    }
    // The browser takes Escape for itself while it holds the mouse. The player meant the menu.
    if (wanted && !asking && !hasEscape() && now - caught > BROWSER_MS && document.hasFocus()) {
      key(KEYS.Escape, true, now)
      key(KEYS.Escape, false, now)
    }
  }, { signal })

  function active() {
    if (!document.hasFocus()) for (const k of [...held]) key(k, false, performance.now())
    post(EV.active, document.hidden ? 0 : document.hasFocus() ? 2 : 1, 0, performance.now())
  }
  addEventListener('focus', active, { signal })
  addEventListener('blur', active, { signal })
  document.addEventListener('visibilitychange', active, { signal })

  return {
    active,
    locked,
    // the mouse is free and a click would catch it
    missing: () => wanted && !asking && !locked(),
    // At the click that starts the game, and before full screen, which uses the click up. The map comes seconds later:
    // by then the browser would want another click.
    hold() {
      holding = true
      lock()
    },
    free() {
      wanted = holding = false
      if (locked()) document.exitPointerLock()
    },
    resize: (w, h) => post(EV.size, w, h, performance.now()),
    grab(on) {
      wanted = on
      if (on) holding = false
      // without a click this works where the page itself had let go of the mouse
      if (on && !locked()) {
        lock()
        if (navigator.userActivation?.isActive) onClick()
      }
      if (!on && !holding && locked()) document.exitPointerLock()
      onMouse()
    },
    motion() {
      const m = [Math.trunc(x), Math.trunc(y)]
      x -= m[0]
      y -= m[1]
      return m
    },
    copy: (text) => navigator.clipboard?.writeText(text).catch(() => {}),
    newest: () => newest,
    moves: () => moves,
    raw,
  }
}
