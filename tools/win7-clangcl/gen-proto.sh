#!/bin/bash
# builds a host (linux) protoc from the bundled protobuf source and generates the emu's .pb.cc/.pb.h files.
# this replaces premake5.lua's --genproto, which on a linux host targeting windows runs protoc.exe via wine.
#   env: ABSL_SRC (abseil-cpp checkout, tag 20250512.1), JOBS
# needs: dep sources extracted (build-deps.sh 64 --all-ext)
set -euo pipefail
GBE_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
ABSL_SRC="${ABSL_SRC:?set ABSL_SRC to an abseil-cpp checkout (tag 20250512.1)}"
PB="$GBE_DIR/build/deps/win/clangcl/protobuf"

if [ ! -x "$PB/build-host/protoc" ]; then
  cmake -S "$PB" -B "$PB/build-host" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_CXX_STANDARD=17 \
    -Dprotobuf_BUILD_TESTS=OFF -Dprotobuf_BUILD_CONFORMANCE=OFF -Dprotobuf_BUILD_EXAMPLES=OFF \
    -Dprotobuf_WITH_ZLIB=OFF -Dprotobuf_BUILD_SHARED_LIBS=OFF \
    -Dprotobuf_FORCE_FETCH_DEPENDENCIES=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
    -DFETCHCONTENT_SOURCE_DIR_ABSL="$ABSL_SRC"
  ninja -C "$PB/build-host" -j"${JOBS:-$(nproc)}" protoc
fi
PROTOC="$PB/build-host/protoc"
"$PROTOC" --version

cd "$GBE_DIR"
out=proto_gen/win
mkdir -p "$out/tf2"
I="-I$PB/src"
"$PROTOC" $I dll/gc_steam/steammessages.proto -I./dll/gc_steam --cpp_out=$out
"$PROTOC" $I dll/gc_tf2/*.proto -I./dll/gc_steam -I./dll/gc_tf2 --cpp_out=$out/tf2
"$PROTOC" $I dll/net.proto -I./dll/ --cpp_out=$out
echo "generated $(find $out -type f | wc -l) files in $out"
