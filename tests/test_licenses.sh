#!/bin/bash
# tests/test_licenses.sh — every license text LICENSES.txt names travels in the package, and packaging stops when one
# is missing or empty. Runs the real tools/package_windows.sh on a make-believe repository (a few bytes per program,
# DLL and license; nothing is compiled), then takes each named file away, and empties it.
# Needs an MSYS2 UCRT64 shell (dlltool, zip, tar, strings). Writes only under build/.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
T=$(mktemp -d "$PWD/build/test_licenses.XXXXXX")
trap 'rm -rf "$T"' EXIT
export LC_ALL=C

fail() { echo "FAIL: $*"; exit 1; }
fake() { mkdir -p "$(dirname "$1")"; printf '%s\n' "${2:-the text of $1}" > "$1"; }  # fake <file> [content]

# ---- the repository: what the packaging reads from this tree, as it is here
R=$T/repo
mkdir -p "$R"
tar -cf - CHANGELOG.es.txt LICENSE recomplauncher.json play.cmd play-with-options.cmd README-installed.txt \
    README-installed.es.txt licenses data/pipe_keys3.bin third_party/fonts third_party/imgui/LICENSE.txt \
    third_party/smaa/LICENSE.txt tools/package_windows.sh tools/licenses_txt.sh tools/scan_package.sh \
    tools/gamelib_entry.c tools/windows/pmtok-recomp.def runtime/cpu.h runtime/dtstep.h runtime/simd.h \
    runtime/simd_fp.h runtime/gamelib.h runtime/modules.h runtime/hle/hle_symbols.txt | tar -xf - -C "$R"
# ---- what a build leaves in build/
for exe in rel/pmtok-recomp.exe helper/pmtokgen/pmtokgen.exe zig/zig.exe; do fake "$R/build/$exe" '#!/bin/sh'; done
fake "$R/build/zig/LICENSE"
mkdir -p "$R/build/zig-slim/rt" "$R/build/dist"
SP=$R/build/gen-venv/Lib/site-packages
fake "$SP/capstone-5.0.9.dist-info/LICENSE.TXT"
fake "$SP/lz4-4.4.5.dist-info/licenses/LICENSE"
fake "$SP/pyinstaller-6.22.3.dist-info/licenses/COPYING.txt"
fake "$SP/packaging-26.4.dist-info/licenses/LICENSE"  # (not inside pmtokgen/: its text must not travel unnamed)
unicorn_source() {  # unicorn_source <content of its COPYING>
    fake "$T/unicorn/unicorn-2.1.4/src/qemu/COPYING" "$1"
    fake "$T/unicorn/unicorn-2.1.4/src/qemu/COPYING.LIB"
    [ -n "$1" ] || : > "$T/unicorn/unicorn-2.1.4/src/qemu/COPYING"
    tar -czf "$R/build/dist/unicorn-2.1.4.tar.gz" -C "$T/unicorn" unicorn-2.1.4
}
unicorn_source "the GPL"
# ---- FFmpeg (DEPS), with a file for every DLL licenses_txt.sh declares: the packaging copies them all from here
D=$T/deps
for dll in $(sed -n 's/^ *\[\([^]]*\.dll\)\]=.*/\1/p' tools/licenses_txt.sh); do fake "$D/bin/$dll"; done
fake "$D/COPYING.LGPLv2.1"
fake "$D/ffmpeg-build.txt"
fake "$D/src/ffmpeg-9.0.2.tar.xz"
# ---- MSYS2's licenses; its ldd (these programs import nothing) and py (where Python and its license are)
M=$T/msys
for l in SDL3/LICENSE.txt libiconv/COPYING libiconv/COPYING.LIB opus/COPYING shaderc/LICENSE glslang/LICENSE.txt \
    spirv-tools/LICENSE gcc/COPYING.RUNTIME gcc/COPYING3 winpthreads/COPYING vulkan-memory-allocator/LICENSE.txt; do
    fake "$M/ucrt64/share/licenses/$l"
done
fake "$M/usr/bin/ldd" '#!/bin/sh'
mkdir -p "$T/python"
printf '#!/bin/sh\necho "%s"\n' "$T/python" > "$M/usr/bin/py"
chmod +x "$M/usr/bin/py" "$M/usr/bin/ldd"
fake "$T/python/LICENSE.txt"

package() {  # the real packaging, on the make-believe repository; its output in package.log
    rm -f "$R"/build/dist/*.zip
    (cd "$R" && env MSYS2_ROOT="$M" DEPS="$D" SKIP_BUILD=1 B=build/rel bash tools/package_windows.sh) \
        > "$T/package.log" 2>&1
}

# ---- everything there: it packages
package || { tail -20 "$T/package.log"; fail "packaging with everything in place"; }
ls "$R"/build/dist/*.zip > /dev/null || fail "no zip"
S=$(echo "$R"/build/dist/PMTOK-Recomp-*-Windows-x64)

# the list LICENSES.txt must name, and the folder must carry, no more and no less
EXPECTED=$(sort <<'EOF'
Baloo2-OFL.txt
DejaVu.txt
SDL3-LICENSE.txt
ffmpeg-build.txt
ffmpeg.COPYING.LGPLv2.1
fsr1.txt
gcc.COPYING.RUNTIME
gcc.COPYING3
glslang-LICENSE.txt
imgui.txt
libiconv/COPYING
libiconv/COPYING.LIB
opus-COPYING
python/capstone-llvm.txt
python/capstone.txt
python/lz4-library.txt
python/lz4.txt
python/pyinstaller.txt
python/python.txt
python/unicorn.COPYING.LIB
python/unicorn.txt
shaderc-LICENSE
smaa.txt
spirv-tools-LICENSE
vma.txt
volk.txt
winpthreads-COPYING
zig.txt
EOF
)
NAMED=$(grep -oE 'licenses/[A-Za-z0-9_+./-]+' "$S/LICENSES.txt" | sed 's|[./]*$||; s|^licenses/||' | sort -u)
SHIPPED=$(cd "$S/licenses" && find . -type f | sed 's|^\./||' | sort)
differ() {  # differ <expected> <got> <what is wrong>: the lines apart, and stop (< only expected, > only got)
    [ "$1" != "$2" ] || return 0
    echo "$1" > "$T/expected"
    echo "$2" > "$T/got"
    diff "$T/expected" "$T/got" || true
    fail "$3"
}
differ "$EXPECTED" "$NAMED" "LICENSES.txt names another list"
differ "$NAMED" "$SHIPPED" "licenses/ is not what is named"
same() { cmp -s "$1" "$S/licenses/$2" || fail "licenses/$2 is not the text of $1"; }
same "$SP/capstone-5.0.9.dist-info/LICENSE.TXT" python/capstone.txt
same "$SP/lz4-4.4.5.dist-info/licenses/LICENSE" python/lz4.txt
same "$SP/pyinstaller-6.22.3.dist-info/licenses/COPYING.txt" python/pyinstaller.txt
same "$T/unicorn/unicorn-2.1.4/src/qemu/COPYING" python/unicorn.txt
same "$T/unicorn/unicorn-2.1.4/src/qemu/COPYING.LIB" python/unicorn.COPYING.LIB
same "$M/ucrt64/share/licenses/vulkan-memory-allocator/LICENSE.txt" vma.txt
same licenses/volk.txt volk.txt
same licenses/fsr1.txt fsr1.txt
same licenses/lz4-library.txt python/lz4-library.txt
same licenses/capstone-llvm.txt python/capstone-llvm.txt

# ---- each named license taken away, then left empty: it stops and says which
check() { (cd "$R" && sh tools/licenses_txt.sh "$S" > /dev/null 2> "$T/err"); }
stops() {  # stops <name> <how it was broken>
    if check; then fail "LICENSES.txt was written with licenses/$1 $2"; fi
    grep -qF -e "licenses/$1," -e "licenses/$1 " "$T/err" || { cat "$T/err"; fail "licenses/$1 $2: it does not say so"; }
}
check || { cat "$T/err"; fail "licenses_txt.sh with everything in place"; }
n=0
for name in $NAMED; do
    mv "$S/licenses/$name" "$T/aside"
    stops "$name" missing
    : > "$S/licenses/$name"
    stops "$name" empty
    mv "$T/aside" "$S/licenses/$name"
    n=$((n + 1))
done
check || { cat "$T/err"; fail "licenses_txt.sh after putting everything back"; }
echo "licenses: $n named files, each one missing and empty stops it"

# ---- the whole packaging stops too, and leaves no zip, when the source of a text is missing or empty
no_package() {  # no_package <what was broken> <what the output must name>
    if package; then fail "it packaged with $1"; fi
    ! ls "$R"/build/dist/*.zip > /dev/null 2>&1 || fail "a zip was left with $1"
    grep -qF "$2" "$T/package.log" || { tail -5 "$T/package.log"; fail "$1: the output does not name $2"; }
    echo "packaging stops with $1"
}
mv "$SP/capstone-5.0.9.dist-info/LICENSE.TXT" "$T/aside"
no_package "Capstone's license missing" capstone
mv "$T/aside" "$SP/capstone-5.0.9.dist-info/LICENSE.TXT"
: > "$R/build/zig/LICENSE"
no_package "zig's license empty" licenses/zig.txt
fake "$R/build/zig/LICENSE"
mv "$T/python/LICENSE.txt" "$T/aside"
no_package "Python's license missing" licenses/python/python.txt
mv "$T/aside" "$T/python/LICENSE.txt"
unicorn_source ""
no_package "Unicorn's COPYING empty" licenses/python/unicorn.txt
unicorn_source "the GPL"
package || { tail -20 "$T/package.log"; fail "packaging once everything is back"; }
echo "licenses: OK"
