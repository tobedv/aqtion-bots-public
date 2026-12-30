common_src += files('hunk.c', 'net.c', 'system.c')
client_src += files('commands.c', 'http.c', 'sound.c', 'video.c')

config.set10('USE_SYSCON', true)

test_funcs = [
  'memccpy',
  'strchrnul',
  'strnlen',
]

foreach func: test_funcs
  if cc.has_function(func, args: '-D_GNU_SOURCE', prefix: '#include <string.h>')
    config.set('HAVE_' + func.to_upper(), true)
  endif
endforeach

if get_option('web-threads')
  common_src += files('threads.c')
  # the older file system would send every call to the page
  engine_args += '-pthread'
  exe_link_args += ['-pthread', '-sPTHREAD_POOL_SIZE=2', '-sWASMFS',
    '-sINCOMING_MODULE_JS_API=instantiateWasm,mainScriptUrlOrBlob,print,printErr']
  web_exports = ',wasmMemory,PThread'
else
  web_exports = ''
endif

# com_abortframe and the image libraries use longjmp
engine_args += ['-sSUPPORT_LONGJMP=wasm']

exe_link_args += [
  '-O3',
  '-sSUPPORT_LONGJMP=wasm',
  '-sENVIRONMENT=web' + (get_option('web-threads') ? ',worker' : ''),
  '-sMODULARIZE=1',
  '-sEXPORT_ES6=1',
  '-sEXPORT_NAME=createClient',
  '-sINVOKE_RUN=0',
  '-sFORCE_FILESYSTEM=1',
  '-sALLOW_MEMORY_GROWTH=1',
  '-sINITIAL_MEMORY=256MB',
  '-sMAXIMUM_MEMORY=1GB',
  '-sSTACK_SIZE=4MB',
  '-sMIN_WEBGL_VERSION=2',
  '-sMAX_WEBGL_VERSION=2',
  '-sGL_ENABLE_GET_PROC_ADDRESS=1',
  '-sEXPORTED_RUNTIME_METHODS=FS,callMain,stringToNewUTF8,UTF8ToString,HEAPU8' + web_exports,
  '-sEXPORTED_FUNCTIONS=_main,_free',
]

# A finished game as a part of a page is a second engine: this one's objects and this, see replay.c. It isn't in q2pro.
static_library('replay', 'replay.c',
  dependencies:          zlib,
  include_directories:   include_directories('../../inc', '../..'),
  gnu_symbol_visibility: 'hidden',
  c_args:                ['-DUSE_CLIENT=1', '-DUSE_REF=1', engine_args],
  build_by_default:      false,
)
