// exports.js CLIENT ENGINE THREADED REPLAY : what a page can reach in the files that players get, held to the lists below.
// REPLAY plays no game and has no line to a server;
// its calls belong to it alone.
const CLIENT = 'enter mount mouseTest unmount'
// what Emscripten puts there itself, and EXPORTED_RUNTIME_METHODS
const RUNTIME = `FS FS_createDataFile FS_createPath FS_preloadFile FS_unlink HEAPU8 UTF8ToString addRunDependency callMain
  ctx removeRunDependency stringToNewUTF8 _free _main`
const HERE = `${RUNTIME} FS_createDevice FS_createLazyFile preInit _Web_AddPack _Web_Command _Web_Cvar _Web_Event
  _Web_Frame _Web_Leave _Web_MapFetched _Web_MapProgress _Web_PacketBuffer _Web_PacketCommit _Web_SaveConfig _Web_SetName`
const want = {
  client: CLIENT,
  engine: HERE,
  // RenderStep, PictureDrawn and `picture` are for its own render thread
  'engine with threads': `${RUNTIME} PThread wasmMemory picture _Web_Call _Web_Cvar _Web_Event _Web_MapFetched
    _Web_MapProgress _Web_Motion _Web_PictureDrawn _Web_RenderStep _Web_Shared _Web_Wake`,
  'engine of the playback': `${HERE} _Web_ReplayFly _Web_ReplayFollow _Web_ReplaySeat _Web_ReplaySeen _Web_ReplayThrough`,
}

const [client, ...engines] = await Promise.all(Bun.argv.slice(2).map((f) => Bun.file(f).text()))
const namesOf = (js) => [...new Set([...js.matchAll(/\bModule(?:\["([^"]+)"\]|\.([\w$]+))\s*(?:\|\||&&|\?\?)?=(?!=)/g)].map((m) => m[1] ?? m[2]))]
const has = [new Bun.Transpiler({ loader: 'js' }).scan(client).exports, ...engines.map(namesOf)]
let wrong = has.length !== Object.keys(want).length
Object.entries(want).forEach(([part, text], i) => {
  const list = text.split(/\s+/)
  const more = (has[i] ?? []).filter((n) => !list.includes(n))
  const less = list.filter((n) => !has[i]?.includes(n))
  if (more.length || less.length) {
    wrong = true
    console.error(`the ${part}'s exports are not the list in exports.js: ${[...more.map((n) => `+${n}`), ...less.map((n) => `-${n}`)].join(' ')}`)
  }
})
process.exit(wrong ? 1 : 0)
