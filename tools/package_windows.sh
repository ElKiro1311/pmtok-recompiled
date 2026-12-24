#!/bin/bash
# tools/package_windows.sh — the player package for 64-bit Windows: build/dist/PMTOK-Recomp-<version>-Windows-x64.zip
# and its sha256. `make dist` calls it with the game code's flags (GENFLAGS) so zig's slim runtime matches them.
#
# What goes inside (nothing of the game: the code is built on the player's PC from their own extracted copy):
#   pmtok-recomp.exe              release build (no console window, no path of this machine inside)
#   the MSYS2 DLLs it needs       walked from its imports; none from the system
#   data/pipe_keys3.bin           shader/pipeline fingerprints (hashes, no content)
#   fonts/                        the two substitute fonts (the game's own are Nintendo's)
#   gamelib-src/                  the headers, gamelib_entry.c and the HLE names the game code is built with
#   pmtokgen/                     the game-code generator (PyInstaller)
#   zig/                          the compiler the start screen builds the game code with (slim, tools/zig_slim.sh)
#   pmtok-recomp.dll.a            the executable's import library, which the game code links against
#   play.cmd, play-with-options.cmd, README-installed.txt/.es.txt, LICENSE, LICENSES.txt, licenses/
#   recomplauncher.json           how RecompLauncher sets the game up, starts it and shows its settings
# The sources of the GPL/LGPL parts that go inside stay beside the zip, in build/dist/, as LICENSES.txt says.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
# A temporary directory of our own, in the build folder: zig, dlltool and windres need one, and the TMP of whatever
# started this may be missing or unwritable (a build started with a closed stdin, a launcher-like environment).
mkdir -p build/.pkgtmp
export TMP="$(cygpath -w "$ROOT/build/.pkgtmp" 2>/dev/null || echo "$ROOT/build/.pkgtmp")"
export TEMP="$TMP" TMPDIR="$TMP"
B=${B:-build/rel}
JOBS=${JOBS:-8}
DIST=build/dist
VER=$(head -n 1 CHANGELOG.es.txt | cut -d' ' -f1)
[ -n "$VER" ] || { echo "package: no version on the first line of CHANGELOG.es.txt"; exit 1; }
NAME=PMTOK-Recomp-$VER-Windows-x64
STAGE=$DIST/$NAME
MSYS2_ROOT=${MSYS2_ROOT:-C:/msys64}
export PATH="$MSYS2_ROOT/ucrt64/bin:$MSYS2_ROOT/usr/bin:$PATH"
GENFLAGS=${GENFLAGS:---O1 -fno-strict-aliasing -fvisibility=hidden -Iruntime -D_FILE_OFFSET_BITS=64 -march=x86-64-v3}
T0=$SECONDS
ms() { echo "   [$(( SECONDS - T0 ))s] $*"; }

echo "== package: $NAME"
rm -rf "$STAGE"
mkdir -p "$STAGE"/{data,fonts,gamelib-src,licenses}

echo "== 1/8 release build (B=$B, RELEASE=1)"
if [ "${SKIP_BUILD:-0}" = 1 ] && [ -x "$B/pmtok-recomp.exe" ]; then
    ms "using $B/pmtok-recomp.exe as it is"
else
    make -j"$JOBS" B="$B" RELEASE=1 ${DEPS:+DEPS="$DEPS"} > "${B//\//_}_build.log" 2>&1 || \
        { tail -20 "${B//\//_}_build.log"; echo "package: the release build failed"; exit 1; }
    ms "built $B/pmtok-recomp.exe"
fi
cp "$B/pmtok-recomp.exe" "$STAGE/"

echo "== 2/8 data, fonts and the game-code sources"
cp data/pipe_keys3.bin "$STAGE/data/"
cp third_party/fonts/Baloo2/Baloo2-SemiBold.ttf third_party/fonts/DejaVu/DejaVuSans.ttf "$STAGE/fonts/"
cp runtime/cpu.h runtime/dtstep.h runtime/simd.h runtime/simd_fp.h runtime/gamelib.h runtime/modules.h "$STAGE/gamelib-src/"
cp tools/gamelib_entry.c runtime/hle/hle_symbols.txt "$STAGE/gamelib-src/"

echo "== 3/8 import library for the game code"
mkdir -p "$B"
if [ ! -f "$STAGE/pmtok-recomp.dll.a" ]; then
    dlltool -m i386:x86-64 -D pmtok-recomp.exe -d tools/windows/pmtok-recomp.def -l "$STAGE/pmtok-recomp.dll.a"
    ms "pmtok-recomp.dll.a ($(du -h "$STAGE/pmtok-recomp.dll.a" | cut -f1))"
fi

echo "== 4/8 the game-code generator (PyInstaller)"
if [ -x build/helper/pmtokgen/pmtokgen.exe ]; then
    ms "using build/helper/pmtokgen as it is"
else
    make gen-helper > build_genhelper.log 2>&1 || { tail -20 build_genhelper.log; echo "package: gen-helper failed"; exit 1; }
    ms "built build/helper/pmtokgen"
fi
cp -r build/helper/pmtokgen "$STAGE/pmtokgen"

echo "== 5/8 zig, slimmed for C builds on the player's machine"
if [ ! -x build/zig/zig.exe ]; then
    tools/fetch_zig.sh > build_fetchzig.log 2>&1 || { tail -20 build_fetchzig.log; echo "package: fetch_zig failed"; exit 1; }
fi
if [ ! -d build/zig-slim/rt ] || [ "${REBUILD_ZIG:-0}" = 1 ]; then
    # shellcheck disable=SC2086
    tools/zig_slim.sh $GENFLAGS > build_zigslim.log 2>&1 || { tail -25 build_zigslim.log; echo "package: zig_slim failed"; exit 1; }
fi
cp -r build/zig-slim "$STAGE/zig"
ms "zig: $(du -sh "$STAGE/zig" | cut -f1)"

echo "== 6/8 the MSYS2 DLLs it imports (and theirs, recursively)"
declare -A seen=()
queue=("$STAGE/pmtok-recomp.exe")
# The FFmpeg DLLs built from source (DEPS) sit outside MSYS2, so the import walk below would never
# find them: copy them next to the exe and seed the walk with them, so their MSYS2 imports (the
# compiler runtime, zlib if any) come along.
if [ -n "${DEPS:-}" ]; then
    [ -d "$DEPS/bin" ] || { echo "package: DEPS=$DEPS has no bin/ (run tools/build_deps_windows.sh first)"; exit 1; }
    cp "$DEPS"/bin/*.dll "$STAGE/"
    queue+=("$DEPS"/bin/*.dll)
    ms "FFmpeg (DEPS): $(cd "$DEPS/bin" && ls *.dll | tr '\n' ' ')"
fi
n=0
while [ ${#queue[@]} -gt 0 ]; do
    f="${queue[0]}"
    queue=("${queue[@]:1}")
    while IFS= read -r line; do
        p="${line##*=> }"; p="${p%% (*}"
        case "$p" in
            /ucrt64/*) ;;
            *) continue ;;
        esac
        name=$(basename "$p")
        [ -n "${seen[$name]:-}" ] && continue
        seen[$name]="$p"
        cp "$MSYS2_ROOT$p" "$STAGE/"
        queue+=("$p")
        n=$((n + 1))
    done < <(ldd "$f" 2>/dev/null || true)
done
ms "$n DLLs, $(du -sh "$STAGE" | cut -f1) so far"

echo "== 7/8 licenses"
# only what goes inside: one license file per DLL in the package (licenses_txt.sh checks the pairs),
# plus the vendored fonts, what is compiled into the program, zig and the pieces inside pmtokgen/. Not the whole
# MSYS2 licenses tree. licenses_txt.sh (step 8) stops if a file LICENSES.txt names is missing or empty.
L="$MSYS2_ROOT/ucrt64/share/licenses"
cp "$L/SDL3/LICENSE.txt" "$STAGE/licenses/SDL3-LICENSE.txt"
mkdir -p "$STAGE/licenses/libiconv"
cp "$L"/libiconv/COPYING* "$STAGE/licenses/libiconv/"
cp "$L/opus/COPYING" "$STAGE/licenses/opus-COPYING"
cp "$L/shaderc/LICENSE" "$STAGE/licenses/shaderc-LICENSE"
cp "$L/glslang/LICENSE.txt" "$STAGE/licenses/glslang-LICENSE.txt"
cp "$L/spirv-tools/LICENSE" "$STAGE/licenses/spirv-tools-LICENSE"
cp "$L/gcc/COPYING.RUNTIME" "$STAGE/licenses/gcc.COPYING.RUNTIME"
cp "$L/gcc/COPYING3" "$STAGE/licenses/gcc.COPYING3"
cp "$L/winpthreads/COPYING" "$STAGE/licenses/winpthreads-COPYING"
cp third_party/imgui/LICENSE.txt "$STAGE/licenses/imgui.txt"
cp third_party/smaa/LICENSE.txt "$STAGE/licenses/smaa.txt"
cp "$L/vulkan-memory-allocator/LICENSE.txt" "$STAGE/licenses/vma.txt"
# licenses/: the notices no installed package or vendored folder carries, as their authors publish them
#   volk.txt           https://github.com/zeux/volk  LICENSE.md (vulkan-sdk-1.4.350.1, as tools/android/build_deps.sh)
#   fsr1.txt           https://github.com/GPUOpen-Effects/FidelityFX-FSR  license.txt
#   lz4-library.txt    https://github.com/lz4/lz4  lib/LICENSE (v1.9.4, the library inside python-lz4 4.4.5)
#   capstone-llvm.txt  https://github.com/capstone-engine/capstone  LICENSE_LLVM.TXT (5.0.9)
cp licenses/volk.txt licenses/fsr1.txt "$STAGE/licenses/"
cp third_party/fonts/Baloo2/OFL.txt "$STAGE/licenses/Baloo2-OFL.txt"
cp third_party/fonts/DejaVu/LICENSE "$STAGE/licenses/DejaVu.txt"
cp build/zig/LICENSE "$STAGE/licenses/zig.txt" 2>/dev/null || true
mkdir -p "$STAGE/licenses/python"
# inside pmtokgen/: Python, PyInstaller's bootloader, Capstone, lz4 and Unicorn. Each package keeps its text in its own
# place, so each is named here.
SP=build/gen-venv/Lib/site-packages
cp "$SP"/capstone-*.dist-info/LICENSE.TXT "$STAGE/licenses/python/capstone.txt"
cp "$SP"/lz4-*.dist-info/licenses/LICENSE "$STAGE/licenses/python/lz4.txt"
cp "$SP"/pyinstaller-*.dist-info/licenses/COPYING.txt "$STAGE/licenses/python/pyinstaller.txt"
cp licenses/capstone-llvm.txt licenses/lz4-library.txt "$STAGE/licenses/python/"
# Unicorn's Python package carries no text: the GPL and the LGPL of its source, the tarball that goes beside the zip
tar -xzOf build/dist/unicorn-*.tar.gz --wildcards '*/src/qemu/COPYING' > "$STAGE/licenses/python/unicorn.txt"
tar -xzOf build/dist/unicorn-*.tar.gz --wildcards '*/src/qemu/COPYING.LIB' > "$STAGE/licenses/python/unicorn.COPYING.LIB"
PYBASE=$(py -3.12 -c 'import sys, os; print(os.path.dirname(sys.executable))' 2>/dev/null || true)
[ -f "$PYBASE/LICENSE.txt" ] && cp "$PYBASE/LICENSE.txt" "$STAGE/licenses/python/python.txt" || true
# The LGPL FFmpeg built from source (DEPS): its license text and configure line inside licenses/,
# and the source tarball the DLLs were built from beside the zip (the release uploads it).
if [ -n "${DEPS:-}" ]; then
    cp "$DEPS"/COPYING.LGPLv2.1 "$STAGE/licenses/ffmpeg.COPYING.LGPLv2.1"
    cp "$DEPS"/ffmpeg-build.txt "$STAGE/licenses/"
    cp "$DEPS/src"/ffmpeg-*.tar.* build/dist/ 2>/dev/null || { echo "package: no FFmpeg source tarball in $DEPS/src"; exit 1; }
elif [ -f build/fflgpl/COPYING.LGPLv2.1 ]; then
    cp build/fflgpl/COPYING* "$STAGE/licenses/"
fi

echo "== 8/8 launchers, readme and the list of licenses"
cp play.cmd play-with-options.cmd README-installed.txt README-installed.es.txt LICENSE recomplauncher.json "$STAGE/"
VER="$VER" sh tools/licenses_txt.sh "$STAGE" > "$STAGE/LICENSES.txt"

echo "== zip"
( cd "$DIST" && rm -f "$NAME.zip" "$NAME.zip.sha256" && zip -q -r -9 "$NAME.zip" "$NAME" )
( cd "$DIST" && sha256sum "$NAME.zip" > "$NAME.zip.sha256" )
ms "build/dist/$NAME.zip ($(du -h "$DIST/$NAME.zip" | cut -f1))"
cat "$DIST/$NAME.zip.sha256"

echo "== scan (personal data, game files)"
bash tools/scan_package.sh "$STAGE" || { echo "package: scan found something that must not be in the package (see above)"; exit 1; }