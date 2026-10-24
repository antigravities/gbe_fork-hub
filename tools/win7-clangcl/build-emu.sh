#!/bin/bash
# builds the gbe_fork emu (release) with clang-cl via premake's ninja generator
# usage: build-emu.sh x64|x86 [ninja targets...]   (default: all release dlls + tools for that arch)
#   env: TC (toolchain dir from gen-toolchain.sh), PREMAKE (premake5 binary), JOBS, GBE_EMUBUILD
# needs: deps built (build-deps.sh) and protobuf sources generated (gen-proto.sh)
set -uo pipefail
GBE_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
TC="${TC:?set TC to the toolchain dir}"
PREMAKE="${PREMAKE:?set PREMAKE to the premake5 binary}"
arch="$1"; shift
cd "$GBE_DIR"
export GBE_WIN7_XINPUT=1   # premake5.lua: link XInput9_1_0 (win7) instead of Xinput (XINPUT1_4.dll, win8+)

# --emubuild is pinned: its default is a timestamp baked into every compile command, which makes ninja
# rebuild everything each time the ninja files are regenerated
"$PREMAKE" --os=windows --cc=msc \
  --deps-dir="$GBE_DIR/build/deps/win/clangcl" --build-dir="$GBE_DIR/build-clangcl" \
  --emubuild="${GBE_EMUBUILD:-clangcl-win7}" ninja >/dev/null || exit 1

targets=("$@")
if [ ${#targets[@]} -eq 0 ]; then
  for p in api_regular api_experimental steamclient_experimental steamclient_experimental_extra \
           steamclient_experimental_stub steamclient_experimental_loader lib_game_overlay_renderer \
           lib_steamnetworkingsockets tool_generate_interfaces tool_lobby_connect; do
    targets+=("${p}_release_${arch}")
  done
  [ "$arch" = x86 ] && targets+=("lib_steam_old_release_x86")
fi

# premake's msc ninja rules call bare cl/lib/rc/copy, so put the per-arch wrappers first on PATH
export PATH="$TC/$arch/bin:$PATH"
cd build/project/ninja/win
all_targets="$(ninja -t targets all | cut -d: -f1)"
existing=()
for t in "${targets[@]}"; do grep -qx "$t" <<<"$all_targets" && existing+=("$t") || echo "skip (no such target): $t"; done
# never fall through to ninja's default target (that's debug_ARM64)
[ ${#existing[@]} -eq 0 ] && { echo "no targets"; exit 1; }
exec ninja -j"${JOBS:-$(nproc)}" -k 0 "${existing[@]}"
