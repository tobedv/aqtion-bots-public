// Full screen or window: one switch for the choice, the key and the button.
// The browser alone knows which it is, so nothing here keeps a copy of it.

const mac = /Mac/.test(navigator.platform)
export const KEY_NAME = mac ? 'Option+Enter' : 'Alt+Enter'

// Where the page can have the Escape key, Escape opens the menu and stays in
// fullscreen. Elsewhere it leaves fullscreen, which nobody asked for.
const keepsEscape = !!navigator.keyboard?.lock

export function createScreen(root, { onChange, onChosen, signal }) {
  const can = document.fullscreenEnabled
  const isFull = () => document.fullscreenElement === root
  let lostByEscape = false
  let leaving = false
  let escape = false

  async function enter() {
    if (!can || isFull()) return
    lostByEscape = false
    try {
      await root.requestFullscreen({ navigationUI: 'hide' })
      // also the keys that would close the tab under a running player
      await navigator.keyboard?.lock?.(['Escape', 'Tab', 'KeyW', 'AltLeft'])
      escape = keepsEscape && isFull()
    } catch {
      // no fresh click, or not allowed here: the game goes on in the window
    }
  }

  async function leave() {
    if (!isFull()) return
    leaving = true
    await document.exitFullscreen().catch(() => {})
  }

  document.addEventListener('fullscreenchange', () => {
    if (!isFull()) {
      lostByEscape = !leaving && !keepsEscape
      navigator.keyboard?.unlock?.()
      escape = false
    }
    leaving = false
    onChange(isFull())
  }, { signal })

  return {
    can,
    isFull,
    // Escape comes as a key like any other
    hasEscape: () => escape,
    enter,
    leave,
    toggle() {
      const full = !isFull()
      onChosen(full)
      return full ? enter() : leave()
    },
    // a click on the game after Escape took fullscreen away
    clicked() {
      if (lostByEscape) enter()
    },
  }
}
