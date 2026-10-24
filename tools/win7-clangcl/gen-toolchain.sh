#!/bin/bash
# generates per-arch wrapper dirs (<out>/x86/bin, <out>/x64/bin) that make clang-cl/lld-link/llvm-lib/llvm-rc
# look like an msvc toolchain targeting windows 7, using an xwin-splatted msvc crt + windows sdk.
# also writes <out>/toolchain-x86.cmake and <out>/toolchain-x64.cmake for the cmake-based deps.
#
# usage: XWIN=/path/to/xwin-splat OUT=/path/to/toolchain-dir gen-toolchain.sh
set -euo pipefail
XWIN="${XWIN:?set XWIN to the xwin splat output dir}"
OUT="${OUT:?set OUT to where the wrappers should go}"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"

# the sdk ships import libs with inconsistent casing (WS2_32.Lib, DbgHelp.Lib, ...) and gbe_fork's premake
# asks for e.g. Ws2_32.lib / Dbghelp.lib; windows doesn't care, linux does. build a dir of case aliases.
for libarch in x86 x86_64; do
  alias_dir="$XWIN/libalias/$libarch"
  mkdir -p "$alias_dir"
  for d in "$XWIN/sdk/lib/um/$libarch" "$XWIN/sdk/lib/ucrt/$libarch" "$XWIN/crt/lib/$libarch"; do
    for f in "$d"/*.[lL][iI][bB]; do
      b="$(basename "$f")"; stem="${b%.*}"; low="${stem,,}"; cap="${low^}"
      for n in "$stem.lib" "$low.lib" "$cap.lib"; do
        [ -e "$d/$n" ] || [ -e "$alias_dir/$n" ] || ln -s "$(readlink -f "$f")" "$alias_dir/$n"
      done
    done
  done
done
# same casing problem for one header (steam_old_lib/dllmain.cpp includes <Softpub.h>)
[ -e "$XWIN/sdk/include/um/Softpub.h" ] || ln -s SoftPub.h "$XWIN/sdk/include/um/Softpub.h"

for arch in x86 x64; do
  case $arch in
    x86) target=i686-pc-windows-msvc; libarch=x86; machine=X86 ;;
    x64) target=x86_64-pc-windows-msvc; libarch=x86_64; machine=X64 ;;
  esac
  bin="$OUT/$arch/bin"
  mkdir -p "$bin"

  incs="/imsvc$XWIN/crt/include /imsvc$XWIN/sdk/include/ucrt /imsvc$XWIN/sdk/include/um /imsvc$XWIN/sdk/include/shared /imsvc$XWIN/sdk/include/winrt"
  libpaths="/libpath:$XWIN/crt/lib/$libarch /libpath:$XWIN/sdk/lib/um/$libarch /libpath:$XWIN/sdk/lib/ucrt/$libarch /libpath:$XWIN/libalias/$libarch"
  # visual studio projects link these by default (AdditionalDependencies), premake relies on that
  vsdefaultlibs="kernel32.lib user32.lib gdi32.lib winspool.lib comdlg32.lib advapi32.lib shell32.lib ole32.lib oleaut32.lib uuid.lib"
  # win7 = NT 6.1; any direct call to a win8+ api declared behind a version guard becomes a compile error
  defs="-D_WIN32_WINNT=0x0601 -DWINVER=0x0601 -DNTDDI_VERSION=0x06010000"
  # 19.44 = the msvc version matching the 14.44 STL, which refuses older _MSC_VER values
  ccflags="--target=$target -fms-compatibility-version=19.44 -fuse-ld=lld -Wno-unused-command-line-argument -Wno-macro-redefined -Wno-invalid-token-paste $defs $incs"

  # cl: compile, and also link when invoked as "cl ... /link ..." (premake's ninja generator does that)
  cat > "$bin/cl" <<EOF
#!/bin/bash
args=("\$@")
for a in "\${args[@]}"; do
  if [[ "\${a,,}" == "/link" || "\${a,,}" == "-link" ]]; then
    exec clang-cl $ccflags "\${args[@]}" $libpaths /machine:$machine $vsdefaultlibs
  fi
done
# compiles go through sccache when it's installed (identical compiles across the steam_api variants become cache hits);
# links above don't, sccache can't cache those anyway
if command -v sccache >/dev/null 2>&1 && [ -z "\${GBE_NO_SCCACHE:-}" ]; then
  # sccache on linux reads "/Tpfoo.cpp" as a path, so spell msvc options with "-" (clang-cl accepts both).
  # an arg is a real path (left alone) when its first component is an existing top-level dir, e.g. /home/...
  conv=()
  for a in $ccflags "\${args[@]}"; do
    if [[ "\$a" == /* ]]; then
      first="\${a#/}"; first="\${first%%/*}"
      if [[ -n "\$first" && -d "/\$first" ]]; then conv+=("\$a"); continue; fi
      a="-\${a#/}"
    fi
    # premake passes sources as /Tp<file> /Tc<file>, which sccache doesn't see as an input file; when the extension
    # already says the language, pass the bare file instead (same meaning for clang-cl)
    case "\$a" in
      -Tp*.cpp|-Tp*.cc|-Tp*.cxx) conv+=("\${a#-Tp}") ;;
      -Tc*.c) conv+=("\${a#-Tc}") ;;
      *) conv+=("\$a") ;;
    esac
  done
  exec sccache clang-cl "\${conv[@]}"
fi
exec clang-cl $ccflags "\${args[@]}"
EOF

  cat > "$bin/link" <<EOF
#!/bin/bash
exec lld-link $libpaths /machine:$machine "\$@"
EOF

  cat > "$bin/lib" <<EOF
#!/bin/bash
exec llvm-lib /machine:$machine "\$@"
EOF

  cat > "$bin/rc" <<EOF
#!/bin/bash
exec llvm-rc -I$XWIN/crt/include -I$XWIN/sdk/include/ucrt -I$XWIN/sdk/include/um -I$XWIN/sdk/include/shared -I$XWIN/sdk/include/winrt "\$@"
EOF

  cat > "$bin/mt" <<EOF
#!/bin/bash
exec llvm-mt "\$@"
EOF

  cat > "$bin/copy" <<'EOF2'
#!/bin/bash
# premake ninja emits windows "copy /B /Y in out"
args=(); for a in "$@"; do case "${a,,}" in /b|/y) ;; *) args+=("$a");; esac; done
exec cp -f "${args[@]}"
EOF2

  chmod +x "$bin"/*

  cat > "$OUT/toolchain-$arch.cmake" <<EOF
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_VERSION 6.1)
set(CMAKE_SYSTEM_PROCESSOR $([ $arch = x86 ] && echo X86 || echo AMD64))
set(CMAKE_C_COMPILER "$bin/cl")
set(CMAKE_CXX_COMPILER "$bin/cl")
set(CMAKE_LINKER "$bin/link")
set(CMAKE_AR "$bin/lib")
set(CMAKE_RC_COMPILER "$bin/rc")
set(CMAKE_MT "$bin/mt")
set(CMAKE_ASM_MASM_COMPILER "llvm-ml")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
EOF
done
echo "toolchain written to $OUT"
