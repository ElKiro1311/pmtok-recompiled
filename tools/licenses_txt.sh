#!/bin/bash
# tools/licenses_txt.sh <staged package folder>: writes that folder's LICENSES.txt — what is inside, under which
# license, and where the source of the copyleft parts is (beside the zip, in build/dist/). Every license file the
# text names must be in the folder with something in it, and every DLL in the folder must be declared: a mismatch is
# an error, not a stale sentence. tools/package_windows.sh calls it; stdout is LICENSES.txt, errors go to stderr.
set -euo pipefail
S=${1:?usage: tools/licenses_txt.sh <staged package folder>}
VER=$(head -n 1 CHANGELOG.es.txt | cut -d' ' -f1)

# the DLLs the folder carries and the license file that must sit in licenses/ for each one
declare -A DLL_LIC=(
    [SDL3.dll]=SDL3-LICENSE.txt
    [libiconv-2.dll]=libiconv/COPYING.LIB
    [avcodec-63.dll]=ffmpeg.COPYING.LGPLv2.1
    [avformat-63.dll]=ffmpeg.COPYING.LGPLv2.1
    [avutil-61.dll]=ffmpeg.COPYING.LGPLv2.1
    [swscale-10.dll]=ffmpeg.COPYING.LGPLv2.1
    [libopus-0.dll]=opus-COPYING
    [libshaderc_shared.dll]=shaderc-LICENSE
    [libgcc_s_seh-1.dll]=gcc.COPYING.RUNTIME
    [libstdc++-6.dll]=gcc.COPYING.RUNTIME
    [libwinpthread-1.dll]=winpthreads-COPYING
)
die() { echo "licenses_txt: $*" >&2; exit 1; }
for dll in "${!DLL_LIC[@]}"; do
    [ -f "$S/$dll" ] || die "$dll is declared but not in $S"
    [ -f "$S/licenses/${DLL_LIC[$dll]}" ] || die "licenses/${DLL_LIC[$dll]} missing for $dll"
done
undeclared=$(cd "$S" && ls *.dll 2>/dev/null | while IFS= read -r d; do [ -n "${DLL_LIC[$d]:-}" ] || echo "$d"; done)
[ -z "$undeclared" ] || die "DLL(s) without a declared license: $(echo "$undeclared" | tr '\n' ' ')"

# the source of the copyleft parts must be beside the zip, or this is the wrong text
FF_TARBALL=$(cd build/dist 2>/dev/null && ls ffmpeg-*.tar.* 2>/dev/null | head -1 || true)
U_SOURCE=$(cd build/dist 2>/dev/null && ls unicorn-*.tar.gz 2>/dev/null | head -1 || true)
[ -n "$FF_TARBALL" ] && [ -n "$U_SOURCE" ] || die "no ffmpeg tarball / unicorn source in build/dist"

# (name every license file in full, "licenses/...": the check below reads the names from this text)
license_text() {
cat <<EOF
Licenses of every part of PMTOK Recomp $VER for 64-bit Windows
==============================================================

This folder is a player package of PMTOK Recomp, an unofficial port of Paper Mario: The Origami King (Nintendo
Switch, 1.0.0) through static recompilation. It contains none of the game's files: the program builds the game's
code on your PC from your own copy of the game, already extracted.

The program
-----------
PMTOK Recomp's own code is under the MIT license: see LICENSE. Its base is LAS Recomp by Peiikai and contributors
(https://github.com/peiikai/LASRecomp, MIT) and EoWRecomp by Nycolazs (https://github.com/Nycolazs/EoWRecomp, MIT).
Paper Mario and everything in the game belong to Nintendo and Intelligent Systems; this is a fan project, not
affiliated with them.

The DLLs in this folder
-----------------------
  SDL3.dll            zlib                         licenses/SDL3-LICENSE.txt
  libiconv-2.dll      LGPL 2.1+                    licenses/libiconv/COPYING.LIB, licenses/libiconv/COPYING
                      (version 1.19.1; its source, exactly as MSYS2 compiles it, is attached to the release — see
                      below — and LGPL lets you relink or replace it)
  avcodec-63.dll      LGPL 2.1+                    licenses/ffmpeg.COPYING.LGPLv2.1
  avformat-63.dll     LGPL 2.1+                    licenses/ffmpeg.COPYING.LGPLv2.1
  avutil-61.dll       LGPL 2.1+                    licenses/ffmpeg.COPYING.LGPLv2.1
  swscale-10.dll      LGPL 2.1+                    licenses/ffmpeg.COPYING.LGPLv2.1
  libopus-0.dll       BSD 3-clause                 licenses/opus-COPYING  (version 1.6.1)
  libshaderc_shared.dll  Apache 2.0                licenses/shaderc-LICENSE  (it also bundles glslang and
                      SPIRV-Tools, Apache 2.0 as well: licenses/glslang-LICENSE.txt, licenses/spirv-tools-LICENSE)
  libgcc_s_seh-1.dll  GPL 3 + GCC Runtime Library Exception   licenses/gcc.COPYING.RUNTIME (the exception),
                      licenses/gcc.COPYING3 (the GPL). The exception lets this package ship the compiled
                      runtime without GPL obligations on the rest of the package.
  libstdc++-6.dll     GPL 3 + GCC Runtime Library Exception   as above
  libwinpthread-1.dll MIT                          licenses/winpthreads-COPYING
Vulkan's loader (vulkan-1.dll) is not in this folder: Windows gets it with the graphics driver, as every
Vulkan program does.

Compiled into pmtok-recomp.exe
------------------------------
  Dear ImGui                          MIT     licenses/imgui.txt
  SMAA                                MIT     licenses/smaa.txt
  Vulkan Memory Allocator             MIT     licenses/vma.txt
  AMD FidelityFX Super Resolution 1   MIT     licenses/fsr1.txt  (adapted in the program's upscaling shaders)
  volk                                MIT     licenses/volk.txt  (the source's Vulkan loader for Android; this
                                              Windows build does not compile it in)

Everything else that goes inside
--------------------------------
  fonts/Baloo2-SemiBold.ttf, DejaVuSans.ttf  SIL OFL 1.1 / free   licenses/Baloo2-OFL.txt, licenses/DejaVu.txt
  pmtokgen/ (the game-code generator; its own scripts are part of PMTOK Recomp):
    Python 3.12            PSF 2.0       licenses/python/python.txt  (with the notices of what Python's Windows
                                         build carries: bzip2, libffi and Microsoft's Visual C++ runtime,
                                         VCRUNTIME140*.dll)
    PyInstaller            GPL 2.0+ with its bootloader exception (pmtokgen.exe is that bootloader), Apache 2.0
                           for its run-time hooks: licenses/python/pyinstaller.txt  (version 6.22.3)
    Capstone               BSD 3-clause  licenses/python/capstone.txt  (version 5.0.9)
      with code from LLVM  NCSA          licenses/python/capstone-llvm.txt
    python-lz4             BSD 3-clause  licenses/python/lz4.txt  (version 4.4.5)
      with the LZ4 library BSD 2-clause  licenses/python/lz4-library.txt  (version 1.9.4)
    Unicorn                GPL 2.0       licenses/python/unicorn.txt  (version 2.1.4)
      parts of it          LGPL 2.1      licenses/python/unicorn.COPYING.LIB
  zig/ (the compiler pmtokgen uses to build the game code)  MIT, LLVM/clang Apache 2.0 with LLVM
                       exception      licenses/zig.txt
  This package, its README-installed.txt and the two .cmd launchers: MIT (see LICENSE).

Source code of the copyleft parts
---------------------------------
Attached to the same GitHub release as this zip (https://github.com/ElKiro1311/pmtok-recompiled/releases),
the exact sources these binaries were built from:
  $FF_TARBALL      FFmpeg, the untouched release; the DLLs were built from it with the configure line in
                   licenses/ffmpeg-build.txt inside this package (LGPL-only configuration: no GPL components).
  $U_SOURCE        Unicorn 2.1.4, the exact source of the version inside pmtokgen/ (PyPI sdist).
  mingw-w64-libiconv-1.19.1-1.src.tar.zst
                   libiconv 1.19.1 as MSYS2 compiles it: the original tarball, its patches and the PKGBUILD.
  mingw-w64-gcc-16.2.0-7.src.tar.zst
                   GCC 16.2.0, the source of libgcc_s_seh-1.dll and libstdc++-6.dll. The exception does not
                   require it; it is here anyway.

Nothing of the game is in this package: no exefs, no romfs, no textures, no music, no text. Your own extracted
copy of version 1.0.0 stays yours.
EOF
}

TEXT=$(license_text)
missing=0
for f in $(printf '%s\n' "$TEXT" | grep -oE 'licenses/[A-Za-z0-9_+./-]+' | sed 's|[./]*$||' | sort -u); do
    if [ ! -f "$S/$f" ] || [ ! -s "$S/$f" ]; then
        echo "licenses_txt: $f, which LICENSES.txt names, is missing or empty in $S" >&2
        missing=1
    fi
done
[ "$missing" = 0 ] || exit 1
printf '%s\n' "$TEXT"
