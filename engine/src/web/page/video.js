export function createVideo(canvas, stats, options) {
  let gl
  let context = 0
  let fence

  return {
    open(GL, samples) {
      context = GL.createContext(canvas, {
        majorVersion: 2,
        minorVersion: 0,
        alpha: false,
        depth: true,
        stencil: true,
        antialias: samples > 1,
        preserveDrawingBuffer: false,
        powerPreference: 'high-performance',
        desynchronized: options.desynchronized,
        enableExtensionsByDefault: true,
      })
      gl = GL.getContext(context)?.GLctx
      return context
    },
    close(GL) {
      if (context) GL.deleteContext(context)
      context = 0
      gl = fence = undefined
    },
    swap() {
      if (!gl) return
      if (fence) gl.deleteSync(fence)
      fence = gl.fenceSync(gl.SYNC_GPU_COMMANDS_COMPLETE, 0)
      gl.flush()
      stats.drawn()
    },
    // one picture in the works at a time, as the desktop's render thread has it
    busy() {
      if (!fence || !gl) return false
      if (gl.getSyncParameter(fence, gl.SYNC_STATUS) !== gl.SIGNALED) return true
      gl.deleteSync(fence)
      fence = undefined
      return false
    },
    // vid_fullscreen: the page's own switch is the only one (screen.js)
    fullscreen() {},
    // gives the graphics memory back at once
    lose() {
      gl?.getExtension('WEBGL_lose_context')?.loseContext()
      gl = fence = undefined
    },
    get attributes() {
      return gl?.getContextAttributes()
    },
    get gl() {
      return gl
    },
  }
}
