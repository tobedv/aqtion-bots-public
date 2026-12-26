#!/usr/bin/env bash
# bootstrap.sh [--engine]: Python tools (macOS, Linux); with --engine also builds the game server with the bots.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
need() { command -v "$1" >/dev/null || { echo "missing: $1 -> $2"; miss=1; }; }
miss=0
case $(uname) in Darwin) pkg="brew install";; *) pkg="sudo apt install";; esac
need git "$pkg git"
need uv "https://docs.astral.sh/uv/getting-started/installation/"
if [[ ${1:-} == --engine ]]; then
  need meson "$pkg meson"
  need ninja "$pkg $([[ $(uname) == Darwin ]] && echo ninja || echo ninja-build)"
  need cc "$([[ $(uname) == Darwin ]] && echo 'xcode-select --install' || echo "$pkg build-essential")"
  case $(uname) in
    Darwin) tool=pkgconf; libs="libcurl: jansson:jansson uuid:ossp-uuid";;
    *) tool=pkg-config; libs="zlib:zlib1g-dev libcurl:libcurl4-openssl-dev jansson:libjansson-dev uuid:uuid-dev gl:libgl-dev";;
  esac
  for x in $libs; do
    pkg-config --exists "${x%%:*}" 2>/dev/null || { echo "missing: library ${x%%:*} -> $pkg $tool ${x#*:}"; miss=1; }
  done
fi
[[ $miss == 0 ]] || exit 1
uv sync --project "$here" --quiet
uv run --project "$here" pytest -q "$here/tests"
if [[ ${1:-} == --engine ]]; then
  dir=$here/engine
  own=(); [[ $(uname) == Darwin ]] || own=(--force-fallback-for=jansson)      # Ubuntu's static one can't go into the game library on x86
  [[ -f $dir/build/build.ninja ]] || meson setup "$dir/build" "$dir" -Dbuildtype=release -Dwerror=false ${own[@]+"${own[@]}"}
  ninja -C "$dir/build" q2proded $(ninja -C "$dir/build" -t targets all | grep -oE '^game[A-Za-z0-9_]*\.(so|dylib)' | sort -u)
  echo "engine built. next: uv run aqbots game && uv run aqbots host --map wfall"
fi
echo "ready"
