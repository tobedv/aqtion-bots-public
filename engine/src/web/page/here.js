// The engine on the page's own thread: every browser can do this.

export function createHere(files, hooks) {
  let engine

  function withText(text, use) {
    const p = engine.stringToNewUTF8(text)
    use(p)
    engine._free(p)
  }

  return {
    async load() {
      engine = await files.engine(hooks)
    },
    get files() {
      return engine.FS
    },
    has: (path) => engine.FS.analyzePath(path).exists,
    start: (args) => engine.callMain(args),
    frame: (draw) => engine._Web_Frame(draw ? 1 : 0),
    event: (type, a, b, time) => engine._Web_Event(type, a, b, time),
    packet(data) {
      const at = engine._Web_PacketBuffer()
      if (!at) return false
      engine.HEAPU8.set(data.length > 4096 ? data.subarray(0, 4096) : data, at)
      engine._Web_PacketCommit(Math.min(data.length, 4096))
      return true
    },
    command: (text) => withText(text + '\n', engine._Web_Command),
    addPack: (path) => withText(path, engine._Web_AddPack),
    setName: (name) => withText(name, engine._Web_SetName),
    mapProgress: (percent, bytes) => engine._Web_MapProgress(percent, bytes),
    mapFetched: (result) => engine._Web_MapFetched(result),
    saveNow(path) {
      engine._Web_SaveConfig()
      return engine.FS.readFile(path, { encoding: 'utf8' })
    },
    cvar(name) {
      let value
      withText(name, (p) => (value = engine.UTF8ToString(engine._Web_Cvar(p))))
      return value
    },
    // tells the server, then stops the engine by an exception
    leave() {
      try {
        engine._Web_Leave()
      } catch (e) {
        if (e?.name !== 'ExitStatus') console.error(e)
      }
    },
    close() {
      engine = undefined
    },
    // for tests
    get module() {
      return engine
    },
  }
}
