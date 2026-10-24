#!/bin/bash
# builds gbe_fork's windows deps with clang-cl (premake5-deps.lua, vs2022 action + ninja cmake generator)
# usage: build-deps.sh 32|64 [premake opts, e.g. --all-build or --build-sdl]
#   env: TC (toolchain dir from gen-toolchain.sh), PREMAKE (premake5 binary), ABSL_SRC (abseil-cpp checkout), JOBS
# run once with --all-ext (no arch needed, pass 64) before the first build to extract the bundled dep sources
set -uo pipefail
GBE_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
TC="${TC:?set TC to the toolchain dir}"
PREMAKE="${PREMAKE:?set PREMAKE to the premake5 binary}"
ABSL_SRC="${ABSL_SRC:?set ABSL_SRC to an abseil-cpp checkout (tag 20250512.1)}"
arch="$1"; shift
cd "$GBE_DIR"
export CMAKE_GENERATOR=Ninja
export GBE_TOOLCHAIN_32="$TC/toolchain-x86.cmake"
export GBE_TOOLCHAIN_64="$TC/toolchain-x64.cmake"
export GBE_ABSL_SRC="$ABSL_SRC"
exec "$PREMAKE" \
  --file=premake5-deps.lua --os=windows \
  --deps-dir="$GBE_DIR/build/deps/win/clangcl" \
  --custom-extractor="$(command -v 7za)" --custom-cmake="$(command -v cmake)" \
  --$arch-build --j="${JOBS:-$(nproc)}" --verbose "$@" vs2022
