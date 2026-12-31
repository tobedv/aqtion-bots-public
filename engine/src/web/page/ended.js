// One plain sentence for each way a game can end.

const say = (why, text) => ({ why, text })

export const LEFT = say('left', 'You left the game.')
export const FAULT = say('fault', 'The game in the browser stopped on a fault.')
export const PICTURE = say('picture', 'The browser lost the picture of the game, so it had to stop.')
export const NO_PICTURE = say('picture', 'The browser could not show the game on this graphics card.')
export const DIED = say('died', 'Last time the browser stopped while the game was starting.')
export const OLD = say('old', 'The site was updated while the game loaded. Reload the page and press Play again.')

// the relay keeps the place of a lost connection for up to 45 s
const OWN = 'It can be your own old connection: that place is free again within a minute.'
export const FULL_NOW = `No place is free right now. ${OWN} Then this page tries again by itself.`

const LOST = 'The connection to the game was lost. Press Play to start again.'
const RELAY = {
  ticket: say('ticket', 'Your ticket for the game was not valid any more. Press Play for a new one.'),
  resume: say('lost', LOST),
  game: say('over', 'That game is not running any more.'),
  gone: say('over', 'The game server has stopped.'),
  restart: say('lost', 'The site is being updated. Your game goes on; press Play again in a minute.'),
  full: say('full', `No place for playing in the browser is free right now. ${OWN}`),
  silent: say('lost', 'The game server does not answer. Press Play to try again.'),
  line: say('lost', LOST),
  unreachable: say('lost', 'The game could not be reached. Press Play to try again.'),
}
export const ofRelay = (reason) => RELAY[reason] ?? RELAY.line

// what a game server says when it does not let somebody in
const REFUSED = [
  [/server is full/i, say('full', 'The game is full.')],
  [/banned/i, say('banned', 'You are banned from this game.')],
  [/password/i, say('password', 'This game needs a password.')],
  [/too many connections/i, say('full', 'Too many people are playing from your address right now.')],
]
export const refusal = (line) => REFUSED.find(([re]) => re.test(line))?.[1]

// `error` is the engine's last word, `lines` the last ones it printed
export function ofEngine(error, lines, lostMap) {
  if (lostMap) return say('fault', `The map ${lostMap} could not be fetched.`)
  if (lines.some((l) => / was kicked\b/.test(l))) return say('kicked', 'You were kicked from the game.')
  const banned = lines.map(refusal).find(Boolean)
  if (banned) return banned
  if (/timed out/i.test(error)) return RELAY.silent
  if (/disconnected|server (was killed|quit|shut|restarted)/i.test(error)) return say('over', 'The game has ended.')
  return { ...FAULT, detail: error.split('\n')[0] }
}
