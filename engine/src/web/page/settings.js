// The player's settings as text: the engine writes them, the site keeps them.

const line = (name) => new RegExp(`^set[as]?[ \\t]+"?${name.replace(/[^\w]/g, '\\$&')}"?[ \\t]+"?([^"\\r\\n]*)"?`, 'gm')

/** What a config sets a setting to, the last time; undefined if it does not. */
export const setting = (config, name) => [...config.matchAll(line(name))].at(-1)?.[1].trim()

// counters of the add-on, new at every kill, and the name, which is the site's
const PASSING = /^set[as]? "?(#(killstreak(max)?|streakcountcolor|streak_msg|zoom|scr_(fps|map)_top)|alive|name)"? /

/**
 * Lines that do something at the start and are nothing the engine saves, such as `draw` and `trigger`. They run after
 * the add-on, whose names they may use, and stay with the settings as they came.
 */
const saved = /^\s*(set[asu]?|bind|unbind|unbindall|alias|unalias|\/\/)\b/
const lines = (config) => config.split('\n').filter((l) => l.trim())
export const plain = (config) => lines(config).filter((l) => !saved.test(l)).join('\n')
export const settingsOf = (config) => lines(config).filter((l) => saved.test(l)).join('\n') + '\n'

// what a line is about: a setting, a key or an alias
const about = /^\s*(?:(set)[asu]?|(bind|alias))\s+(?:"([^"]+)"|(\S+))/
const subject = (l) => {
  const m = about.exec(l)
  return m && `${m[1] ?? m[2]} ${(m[3] ?? m[4]).toLowerCase()}`
}
const byKey = /^\s*unbind\s+"?([^\s"]+)/

/** The lines of a saved config that are the game's own: the player's config says nothing about them. */
export function broughtBy(own, saved) {
  const theirs = new Set(own.split(/[\n;]/).map(subject))
  return new Set(lines(saved).filter((l) => !theirs.has(subject(l))))
}

/**
 * What the player had and what they changed, out of a saved config. The rest stays with the game, so that a later
 * version of it can choose better. The engine does not write keys without a binding, so those get a line here.
 */
export function onlyTheirs(own, saved, brought = new Set()) {
  const now = lines(saved).filter((l) => !l.startsWith('//'))
  const bound = new Set(now.map(subject))
  const free = lines(own).map((l) => byKey.exec(l)?.[1]).filter((k) => k && !bound.has(`bind ${k.toLowerCase()}`))
  for (const l of brought) {
    const key = subject(l)
    if (key?.startsWith('bind ') && !bound.has(key)) free.push(key.slice(5))
  }
  return [
    ...(/^\s*unbindall\s*$/m.test(own) ? ['unbindall'] : []),
    ...[...new Set(free)].map((k) => `unbind "${k}"`),
    ...now.filter((l) => !brought.has(l) && !PASSING.test(l)),
  ].join('\n').concat('\n')
}
