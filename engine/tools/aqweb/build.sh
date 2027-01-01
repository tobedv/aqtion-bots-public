#!/bin/bash
# build.sh OUT : everything of the browser client but the packs, ready to be served, and the relay for the host.
#   OUT/web/release.json and what it names    OUT/relay (linux/arm64)
# Needs emcc 7.0.5, meson, ninja, go 1.27 and bun on the PATH, a git checkout or a VERSION file, and no network but Go's modules and
# Emscripten's ports of zlib, libpng and libjpeg. AQWEB_ENGINE=dir takes a build folder with the engine built before,
# AQWEB_ENGINE_THREADS=dir one with the engine with threads, AQWEB_LOOKS=dir puts the pictures for the profile in,
# AQWEB_JOBS=n limits the compilers. AQWEB_SOURCE=url is where players find this very version, for the link on the page;
# {commit} in it becomes the first twelve signs of the commit.
# AQWEB_TEST=1 makes the client for a local test page, which is not in here.
# AQWEB_WORK=dir is where it works, else a new temporary folder that stays.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
out=$(mkdir -p "$1" && cd "$1" && pwd)
# a copy without git has a VERSION file: the engine's version, then the commit it is a copy of
commit=$(sed -n 2p "$repo/VERSION" 2> /dev/null || true)
[ -n "$commit" ] || commit=$(git -C "$repo" rev-parse HEAD)
work=${AQWEB_WORK:-$(mktemp -d)}
mkdir -p "$work"
web=$out/web
mkdir -p "$web"

CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -C "$here" -trimpath -buildvcs=false -ldflags "-s -w" -o "$out/relay" ./cmd/relay

engine=${AQWEB_ENGINE:-}
if [ -z "$engine" ]; then
  engine=$work/engine
  meson setup "$engine" "$repo" --cross-file "$repo/src/web/emscripten.ini" --buildtype release \
    -Daqtion-build=true -Dbase-game=baseaq -Ddefault-game=action
  ninja -C "$engine" ${AQWEB_JOBS:+-j "$AQWEB_JOBS"} q2pro.js
fi
# the same with threads, for pages that may have them
threaded=${AQWEB_ENGINE_THREADS:-}
if [ -z "$threaded" ]; then
  threaded=$work/engine-threads
  meson setup "$threaded" "$repo" --cross-file "$repo/src/web/emscripten.ini" --buildtype release \
    -Daqtion-build=true -Dbase-game=baseaq -Ddefault-game=action -Dweb-threads=true
  ninja -C "$threaded" ${AQWEB_JOBS:+-j "$AQWEB_JOBS"} q2pro.js
fi

# The page of a finished game has an engine of its own: the same objects linked again with src/web/replay.c.
# Nothing of that is in q2pro.js.
ninja -C "$engine" src/web/libreplay.a
again=$(ninja -C "$engine" --quiet -t commands -s q2pro.js)
wrapped=MVD_UpdateClients,CL_AddEntities,R_RenderFrame,Web_InitCommands,Web_SendPacket,Web_RecvPacket,Web_PacketWaiting
[[ $again == *" -o q2pro.js "* ]] || { echo "build.sh: q2pro.js is not linked as expected: $again" >&2; exit 1; }
(cd "$engine" && eval "${again/ -o q2pro.js / -o q2replay.js } src/web/libreplay.a -Wl,--wrap=${wrapped//,/,--wrap=}")

# NAME FILE : puts FILE there under a name that changes with its content, and says the name
named() {
  local ext=${2##*.} sum
  sum=$(shasum -a 256 "$2" | cut -c1-12)
  cp "$2" "$web/$1-$sum.$ext"
  echo "$1-$sum.$ext"
}
page=$repo/src/web/page
entry=site.js
[ -z "${AQWEB_TEST:-}" ] || entry=client.js
bun build "$page/$entry" --target browser --format esm --minify --outfile "$work/client.js" > /dev/null
bun build "$page/replay.js" --target browser --format esm --minify --outfile "$work/replay.js" > /dev/null
bun build "$page/sound-worklet.js" --target browser --minify --outfile "$work/sound.js" > /dev/null
bun build "$page/ring-worklet.js" --target browser --minify --outfile "$work/ring.js" > /dev/null
bun build "$page/net-worker.js" --target browser --format esm --minify --outfile "$work/net.js" > /dev/null
js=$(named q2pro "$engine/q2pro.js")
wasm=$(named q2pro "$engine/q2pro.wasm")
replay_js=$(named q2replay "$engine/q2replay.js")
replay_wasm=$(named q2replay "$engine/q2replay.wasm")
sound=$(named sound "$work/sound.js")
client=$(named client "$work/client.js")
replay=$(named replay "$work/replay.js")
threads_js=$(named threads "$threaded/q2pro.js")
threads_wasm=$(named threads "$threaded/q2pro.wasm")
ring=$(named ring "$work/ring.js")
net=$(named net "$work/net.js")
[ -n "${AQWEB_TEST:-}" ] || bun "$here/exports.js" "$web/$client" "$web/$js" "$web/$threads_js" "$web/$replay_js"

# the notices of all that is in the client, for a link beside the source
em=$(em-config EMSCRIPTEN_ROOT)
ports=$(em-config CACHE)/ports
{
  for f in "$repo/LICENSE" "$em/LICENSE" "$em/system/lib/libc/musl/COPYRIGHT" \
           "$em/system/lib/compiler-rt/LICENSE.TXT" \
           "$ports"/zlib/zlib-*/LICENSE "$ports"/libpng/libpng-*/LICENSE "$ports"/libjpeg/jpeg-*/README; do
    name=$(basename "$(dirname "$f")")
    [ "$f" != "$repo/LICENSE" ] || name=q2pro
    printf '\n==== %s ====\n\n' "$name"
    cat "$f"
  done
  printf '\n==== dlmalloc ====\n\n'
  grep -m1 -A3 'This is a version (aka dlmalloc)' "$em/system/lib/dlmalloc.c"
} > "$work/licences.txt"
licences=$(named licences "$work/licences.txt")

looks=
if [ -n "${AQWEB_LOOKS:-$here/looks}" ] && [ -f "${AQWEB_LOOKS:-$here/looks}/looks.json" ]; then
  from=${AQWEB_LOOKS:-$here/looks}
  # git has the list only: on the host the pictures come from the packs' store
  if [ -d "$from/looks" ]; then
    mkdir -p "$web/looks"
    cp "$from"/looks/* "$web/looks/"
  fi
  looks=$(named looks "$from/looks.json")
fi

source=${AQWEB_SOURCE:-}
COMMIT=$commit SOURCE=${source//\{commit\}/${commit:0:12}} LICENCES=$licences JS=$js WASM=$wasm SOUND=$sound THREADS_JS=$threads_js THREADS_WASM=$threads_wasm RING=$ring NET=$net CLIENT=$client REPLAY=$replay REPLAY_JS=$replay_js REPLAY_WASM=$replay_wasm LOOKS=$looks WEB=$web PACKS=$here/packs.json WORK=$work \
  bun -e '
  const { COMMIT, SOURCE, LICENCES, JS, WASM, SOUND, THREADS_JS, THREADS_WASM, RING, NET, CLIENT, REPLAY, REPLAY_JS, REPLAY_WASM, LOOKS, WEB, PACKS, WORK } = process.env
  const { packs, sounds } = JSON.parse(await Bun.file(PACKS).text())
  const put = async (name, text) => {
    const file = `${name}-${new Bun.CryptoHasher("sha256").update(text).digest("hex").slice(0, 12)}.json`
    await Bun.write(`${WEB}/${file}`, text)
    return file
  }
  const engine = (js, wasm) => ({ engine: js, wasm, wasmSize: Bun.file(`${WEB}/${wasm}`).size })
  const table = await put("sounds", JSON.stringify(sounds))
  const threads = { ...engine(THREADS_JS, THREADS_WASM), worklet: RING, net: NET }
  const replay = engine(REPLAY_JS, REPLAY_WASM)
  const files = JSON.stringify({ ...engine(JS, WASM), worklet: SOUND, sounds: table, packs, threads, replay })
  const other = /^(common|items|voices|more|aq2pro|fine|sky-.*)$/
  await Bun.write(`${WEB}/release.json`, JSON.stringify({
    engine: COMMIT.slice(0, 12), client: CLIENT, replay: REPLAY, files: await put("files", files), ...(LOOKS && { looks: LOOKS }),
    sounds: table,
    ...(SOURCE && { source: SOURCE }), licences: LICENCES,
    maps: Object.keys(packs).filter((n) => !other.test(n)),
  }, null, 1) + "\n")
  '
echo "client $commit in $out"
