# Building gbe_fork for Windows 7 with clang-cl on Linux (arm64)

`.github/workflows/hub-build.yml` does all of this on GitHub for every push to `dev`. The dlls are in the run's artifact,
and a `hub-*` tag also makes a release with them. The built dependencies and the compiler cache are kept between runs.
Microsoft's files are not, they're downloaded from Microsoft every time.

This documents exactly how the Windows 7 compatible x86 + x64 builds of gbe_fork were produced on
2026-10-24, cross-compiled from an arm64 Linux SBC (Armbian 26.8.3 "resolute", Ubuntu base, 8 cores, 7.6 GB RAM).
An agent should be able to follow it top to bottom to reproduce the build.

Base: upstream `Detanup01/gbe_fork`, branch `dev`, commit `f7bbd18130d184048fcb1784a622ed846dec589b` ("fix linux build").
The win7 changes are one commit on top of that; this README is a second commit.

## Why it's done this way

- gbe_fork's README says MinGW builds don't work with games: the Steam interfaces are C++ classes with vtables,
  so the DLLs must use the MSVC ABI. That rules out mingw/`zig cc` and means clang-cl + lld-link.
- There's no Visual Studio on Linux, so the MSVC CRT/STL and the Windows SDK come from Microsoft's VS package feed
  via [xwin](https://github.com/Jake-Shadle/xwin). This requires accepting the Visual Studio Build Tools license:
  <https://go.microsoft.com/fwlink/?LinkId=2086102> (redirects to
  <https://visualstudio.microsoft.com/license-terms/mlt031519/>). Get the human's explicit acceptance first.
- The VS 2022 channel (MSVC 14.44, SDK 10.0.26100) can still target Windows 7. The CRT is linked statically (`/MT`,
  gbe_fork already does this) so no VC++ redistributable is needed on the win7 machine.
- Windows 7 compatibility is enforced by compiling with `_WIN32_WINNT=0x0601` (direct calls to win8+ APIs fail to
  compile) and then verified by scanning the import tables of every output binary.
- gbe_fork's main `premake5.lua` only supports Visual Studio projects or MinGW makefiles for Windows. premake 5.0.0
  has a `ninja` action that supports the `msc` toolset, so we use that and make clang-cl look like `cl.exe` through
  small wrapper scripts.

## 1. Packages (apt)

Needed packages:

```
sudo apt install clang lld llvm cmake ninja-build 7zip build-essential uuid-dev
```

Versions used: clang/lld/llvm 21.1.8, cmake 4.2.3, ninja 1.13.2, 7zip 26.00. `build-essential` + `uuid-dev` are only
for compiling premake from source. Check the x86 backend is present: `clang -print-targets | grep x86`.

Not available from apt (so fetched separately, with the human's ok):

| what | why not apt | source |
|---|---|---|
| premake 5.0.0 | apt only has premake4 | source zip <https://github.com/premake/premake-core/archive/refs/tags/v5.0.0.zip>, built locally |
| xwin 0.10.0 | not packaged | prebuilt <https://github.com/Jake-Shadle/xwin/releases/download/0.10.0/xwin-0.10.0-aarch64-unknown-linux-musl.tar.gz>, sha256 checked against the `.sha256` file next to it (sha256 `6d56d28537a86f37aa3d041318898f25ee3100c6b6ec332ad873c28faf37be23`) |
| abseil-cpp 20250512.1 | gbe_fork bundles protobuf 34.1 but not abseil; apt's libabsl is a different version and built for linux | `git clone --depth 1 --branch 20250512.1 https://github.com/abseil/abseil-cpp` (commit `76bb24329e8bf5f39704eb10d21b9a80befa7c81`) |

Do NOT use the prebuilt premake/cmake/7za binaries in gbe_fork's `third-party/*` submodule branches; build premake
from source and use apt's cmake/7z.

Layout used below (all under `~/builds`, adjust freely):

```
~/builds/gbe_fork                   this repo, with submodules checked out
~/builds/premake-src/premake-core-5.0.0/bin/release/premake5
~/builds/xwin-bin/xwin-0.10.0-aarch64-unknown-linux-musl/xwin
~/builds/xwin-cache                 xwin download cache (~1.6 GB)
~/builds/xwin-sdk                   xwin splat output (~1.1 GB)
~/builds/src/abseil-cpp
~/builds/wintc                      generated toolchain wrappers
```

## 2. Get the source

```
git clone https://github.com/<this private repo> ~/builds/gbe_fork
cd ~/builds/gbe_fork && git submodule update --init third-party/build/linux third-party/build/win \
  third-party/common/linux third-party/common/win third-party/deps/common
```

Only `third-party/deps/common` (dep source tarballs) is actually used. The `third-party/deps/{win,linux,linux-arm}`
submodules hold prebuilt cmake/7za and aren't needed.

## 3. premake from source

```
mkdir -p ~/builds/premake-src && cd ~/builds/premake-src
7z x ~/path/to/premake-src.zip
cd premake-core-5.0.0 && make -f Bootstrap.mak linux -j6
./bin/release/premake5 --version   # premake5 (Premake Build Script Generator) 5.0.0
```

## 4. MSVC CRT + Windows SDK via xwin

```
X=~/builds/xwin-bin/xwin-0.10.0-aarch64-unknown-linux-musl/xwin
$X --accept-license --cache-dir ~/builds/xwin-cache --arch x86,x86_64 list    # sanity check, shows CRT 14.44 / SDK 10.0.26100
$X --accept-license --cache-dir ~/builds/xwin-cache --arch x86,x86_64 splat --output ~/builds/xwin-sdk
```

`--arch x86,x86_64` matters: the default is x86_64 only. The splat takes a long time on an SBC (~30 min, mostly
creating case-insensitive header aliases). It's done when `~/builds/xwin-sdk/sdk/include/um/windows.h` exists.

## 5. Toolchain wrappers

```
cd ~/builds/gbe_fork
XWIN=~/builds/xwin-sdk OUT=~/builds/wintc tools/win7-clangcl/gen-toolchain.sh
```

This writes `~/builds/wintc/{x86,x64}/bin/{cl,link,lib,rc,mt,copy}` and `~/builds/wintc/toolchain-{x86,x64}.cmake`, and
fixes up two casing issues inside the xwin splat (a `libalias/` dir of lowercase/Capitalized `.lib` symlinks and a
`Softpub.h` symlink). Read the script; every flag is commented. Key points:

- `--target=i686-pc-windows-msvc` / `x86_64-pc-windows-msvc`, `-fms-compatibility-version=19.44` (the 14.44 STL
  rejects older `_MSC_VER`), `-fuse-ld=lld`
- `-D_WIN32_WINNT=0x0601 -DWINVER=0x0601 -DNTDDI_VERSION=0x06010000`
- `-Wno-invalid-token-paste`: gbe_fork pastes `__FUNCTION__` onto string literals in macros, which MSVC tolerates
- include dirs: crt, ucrt, um, shared, **winrt** (ingame_overlay needs `midlbase.h` from winrt)
- when `cl` is used to link (premake's ninja rule is `cl $in $links /link $ldflags`), the wrapper appends the lib paths,
  `/machine:` and the libs Visual Studio links by default (`kernel32 user32 gdi32 winspool comdlg32 advapi32 shell32
  ole32 oleaut32 uuid`), because premake relies on VS adding those
- `copy` wrapper: premake's ninja output uses windows `copy /B /Y`

Smoke test (should build, import only KERNEL32.dll, OS version 6.0):

```
cat > /tmp/t.cpp <<'EOF'
#include <windows.h>
#include <string>
#include <vector>
extern "C" __declspec(dllexport) int foo(){ std::vector<std::string> v{"a"}; return (int)v.size() + GetTickCount(); }
EOF
for a in x86 x64; do ~/builds/wintc/$a/bin/cl /nologo /O2 /MT /EHsc /std:c++17 /tmp/t.cpp /LD /Fe:/tmp/t_$a.dll /link; done
llvm-objdump -p /tmp/t_x86.dll | grep 'DLL Name'
```

## 6. Dependencies

The deps script is gbe_fork's own `premake5-deps.lua` with the `vs2022` action (gives MSVC lib naming and `/MT`
flags) but `CMAKE_GENERATOR=Ninja`, per-arch cmake toolchains passed via env (`GBE_TOOLCHAIN_32/64`) and abseil from
a local checkout (`GBE_ABSL_SRC`). See the patch section for the changes to `premake5-deps.lua`.

```
cd ~/builds/gbe_fork
export TC=~/builds/wintc PREMAKE=~/builds/premake-src/premake-core-5.0.0/bin/release/premake5 ABSL_SRC=~/builds/src/abseil-cpp
tools/win7-clangcl/build-deps.sh 64 --all-ext        # extract bundled dep sources into build/deps/win/clangcl
tools/win7-clangcl/build-deps.sh 64 --all-build
tools/win7-clangcl/build-deps.sh 32 --all-build
```

Builds libssq, zlib, mbedtls, curl, protobuf (+abseil), ingame_overlay (+System, mini_detour), opus, portaudio, SDL3.
x64 then x86 took a couple of hours on this board; protobuf is the slow one. Check every
`build/deps/win/clangcl/*/install{32,64}/lib` exists afterwards (libssq installs into `libssq/install*`, and
ingame_overlay's System lib into `ingame_overlay/deps/System/install*`).

If a dep needs rebuilding after changing its cmake defs, delete its `build32`/`build64` dir first (the cmake cache
keeps old flags).

## 7. Protobuf sources

```
tools/win7-clangcl/gen-proto.sh
```

Builds a Linux protoc 34.1 from the bundled protobuf + local abseil (network fetch disabled), then generates
`proto_gen/win/*.pb.{cc,h}` (14 files). This replaces `premake5.lua --genproto`, which on a Linux host targeting
windows runs `protoc.exe` through wine. apt's protoc (3.21) can't be used: generated code must match the library
version exactly.

## 8. The emu

```
tools/win7-clangcl/build-emu.sh x64
tools/win7-clangcl/build-emu.sh x86
```

Generates ninja files from the main `premake5.lua` (`--os=windows --cc=msc ... ninja`), puts the per-arch wrappers
first on PATH and builds the release targets. Output lands in `build-clangcl/win/ninja/release/`:

```
regular/x86/steam_api.dll                 regular/x64/steam_api64.dll
experimental/x86/steam_api.dll            experimental/x64/steam_api64.dll
experimental/x86/steamclient.dll          experimental/x64/steamclient64.dll
steamclient_experimental/steamclient.dll  steamclient_experimental/steamclient64.dll
steamclient_experimental/GameOverlayRenderer.dll  steamclient_experimental/GameOverlayRenderer64.dll
steamclient_experimental/steamclient_loader_x86.exe  steamclient_experimental/steamclient_loader_x64.exe
steamclient_experimental/extra_dlls/steamclient_extra_x86.dll  .../steamclient_extra_x64.dll
steamnetworkingsockets/x86/libsteamnetworkingsockets.dll  steamnetworkingsockets/x64/libsteamnetworkingsockets.dll
steam_old_lib/Steam.dll   (x86 only)
tools/generate_interfaces/generate_interfaces_x86.exe  _x64.exe
tools/lobby_connect/lobby_connect_x86.exe  _x64.exe
```

There is no `steamclient_regular` target on windows in this premake5.lua; the script just skips it.

Notes:
- `--emubuild` is pinned (default `clangcl-win7`). Its default is a timestamp baked into every compile command, so
  without pinning, every regeneration of the ninja files rebuilds everything.
- Always pass explicit targets to ninja: the ninja default target is `debug_ARM64`.

## 9. Verify win7 compatibility

```
cd build-clangcl/win/ninja/release
for f in $(find . -name '*.dll' -o -name '*.exe'); do
  llvm-readobj --file-headers $f | grep -E 'Machine:|MajorOperatingSystemVersion'
done
for f in $(find . -name '*.dll' -o -name '*.exe'); do
  llvm-objdump -p $f | awk '/DLL Name:/{d=$3} /^ +[0-9]+ +[A-Za-z_]/{print d" "$2}'
done | sort -u > /tmp/imports.txt
awk '{print $1}' /tmp/imports.txt | sort | uniq -c
```

Expected: machine I386/AMD64, OS version 6, and only these DLLs: KERNEL32, USER32, ADVAPI32, GDI32, SHELL32, ole32,
COMDLG32, WS2_32, IPHLPAPI, WINMM, bcrypt, dbghelp, dwmapi, dxgi, ntdll, SETUPAPI, XINPUT9_1_0. Specifically:
- no `XINPUT1_4.dll` (win8+). That's what the `GBE_WIN7_XINPUT` change in premake5.lua is for.
- no `api-ms-win-*` imports
- grep the function list for known win8+ APIs (GetSystemTimePreciseAsFileTime, CreateFile2, WaitOnAddress,
  SetThreadDescription, GetCurrentThreadStackLimits, SetDefaultDllDirectories/AddDllDirectory, VirtualAlloc2, ...).
  In the 2026-10-24 build there were 336 unique imports and none of them were win8+.

The agent can't run windows binaries; the human tests on real Windows 7. Results and per-game setup notes are in `TESTED_GAMES.md`.

## 10. Package

```
R=gbe_fork-win7-clangcl; mkdir -p $R && cp -r build-clangcl/win/ninja/release $R/release && find $R -name '*.lib' -delete
7z a -mx9 $R.7z $R
```

## The source changes (commit "win7: clang-cl cross build ...")

`premake5-deps.lua`:
1. `cmake_build()`: if env `GBE_TOOLCHAIN_32` / `GBE_TOOLCHAIN_64` is set, the per-dep toolchain file `include()`s it
   (the upstream `--cmake-toolchain` option takes one file for all archs).
2. zlib: `ZLIB_BUILD_TESTING=OFF`. Its `infcover` test uses `-coverage`, which clang-cl can't link without the
   profile runtime.
3. protobuf: if env `GBE_ABSL_SRC` is set, add `FETCHCONTENT_FULLY_DISCONNECTED=ON`,
   `FETCHCONTENT_SOURCE_DIR_ABSL=<path>` and `protobuf_MSVC_STATIC_RUNTIME=ON`. Upstream sets
   `protobuf_FORCE_FETCH_DEPENDENCIES=ON`, which would `git clone` abseil from github during the build.
4. SDL: when cross building (`GBE_TOOLCHAIN_64` set), add `/DCO_MTA_USAGE_COOKIE=HANDLE` (the SDK only declares that
   type for win8+; SDL looks up `CoIncrementMTAUsage` at runtime anyway) and `SDL_TESTS=OFF`, `SDL_EXAMPLES=OFF`
   (the tests link a unix `m` lib).

5. `cmake_build()`: when cross building, the per-dep toolchain file spells out `/O2 /Ob2 /DNDEBUG`. With Ninja it used to
   replace cmake's release flags instead of adding to them. That left opus and portaudio unoptimized, and with CMake 4.5
   every dependency.

`premake5.lua`:
6. if env `GBE_WIN7_XINPUT` is set, link `Xinput9_1_0` instead of `Xinput`. The SDK's `Xinput.lib` binds to
   `XINPUT1_4.dll`, which only exists on win8+. The emu only uses `XInputGetState`/`XInputSetState`, which
   `XInput9_1_0.dll` (shipped with win7) exports.

`game_overlay_renderer_lib/game_overlay_renderer_lib.cpp`:
7. x86 `VirtualFreeWrapper` exports itself with `#pragma comment(linker, "/EXPORT:" __FUNCTION__ "=" __FUNCDNAME__)`,
   which clang can't evaluate (those aren't preprocessor string literals in clang). Under `__clang__` the pragma
   spells out the name MSVC would produce: `/EXPORT:VirtualFreeWrapper=?VirtualFreeWrapper@@YGXPAX0000000000@Z`
   (verified by compiling the function with the x86 wrapper and checking `llvm-nm`).

All changes are gated on env vars or `__clang__`, so the upstream Visual Studio / Linux builds behave as before.

## Rebasing onto a newer upstream

```
git remote add upstream https://github.com/Detanup01/gbe_fork
git fetch upstream dev
git rebase upstream/dev
```

Conflicts are most likely in `premake5-deps.lua` (dep defs change often). After rebasing: re-extract deps
(`--all-ext`), check the protobuf version in `third-party/deps/common/protobuf/SOURCE.txt` and the abseil version
it pins (`build/deps/win/clangcl/protobuf/cmake/dependencies.cmake`, `abseil-cpp-version`), and update the abseil
checkout to match before rebuilding.

## classic-steam-hub bridge

`dll/classic_hub.cpp` (+ `dll/dll/classic_hub.h`) forwards newly earned achievements to
[classic-steam-hub](https://github.com/assistedbyemdash/classic-steam-hub), which sets them on the real Steam account.
It is only active when the environment has `GBE_CLASSIC_HUB_URL` and `GBE_CLASSIC_HUB_KEY` (the classic launcher sets
them); otherwise it does nothing. Hook point: `Steam_User_Stats::set_achievement_internal`, right where gbe marks an
achievement earned for the first time. Requests go out from a detached worker thread via the emu's libcurl, 5 tries with
backoff on connection errors / 5xx, so the game never blocks on the network.

## Compiler cache

If `sccache` is installed (`sudo apt install sccache`, 0.13.0 used here), the generated `cl` wrappers send compiles
through it (links aren't cached). Two quirks are handled in the wrapper: sccache on Linux reads `/Tpfoo.cpp` as a path,
so MSVC-style options are rewritten to the `-` form (an arg stays as-is when its first path component is an existing
top-level directory), and `-Tp<file>.cpp` / `-Tc<file>.c` become the bare file so sccache sees an input. Cache lives in
`~/.cache/sccache`; `sccache --show-stats` shows hits. Set `GBE_NO_SCCACHE=1` to bypass it. Re-run `gen-toolchain.sh`
after changing the wrapper.
