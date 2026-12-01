#!/bin/bash
# tools/licenses_txt.sh <staged package folder>: writes that folder's LICENSES.txt — what is inside, under which
# license, and where the source of the copyleft parts is (beside the zip, in build/dist/). Every declared file
# must exist, and every DLL in the folder must be declared: a mismatch is an error, not a stale sentence.
# tools/package_windows.sh calls it.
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
for dll in "${!DLL_LIC[@]}"; do
    [ -f "$S/$dll" ] || { echo "licenses_txt: $dll is declared but not in $S"; exit 1; }
    [ -f "$S/licenses/${DLL_LIC[$dll]}" ] || { echo "licenses_txt: licenses/${DLL_LIC[$dll]} missing for $dll"; exit 1; }
done
undeclared=$(cd "$S" && ls *.dll 2>/dev/null | while IFS= read -r d; do [ -n "${DLL_LIC[$d]:-}" ] || echo "$d"; done)
[ -z "$undeclared" ] || { echo "licenses_txt: DLL(s) without a declared license: $(echo "$undeclared" | tr '\n' ' ')"; exit 1; }

# the source of the copyleft parts must be beside the zip, or this is the wrong text
FF_TARBALL=$(cd build/dist 2>/dev/null && ls ffmpeg-*.tar.* 2>/dev/null | head -1 || true)
U_SOURCE=$(cd build/dist 2>/dev/null && ls unicorn-*.tar.gz 2>/dev/null | head -1 || true)
[ -n "$FF_TARBALL" ] && [ -n "$U_SOURCE" ] || { echo "licenses_txt: no ffmpeg tarball / unicorn source in build/dist"; exit 1; }
[ -f "$S/licenses/ffmpeg-build.txt" ] || { echo "licenses_txt: licenses/ffmpeg-build.txt missing"; exit 1; }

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
  libiconv-2.dll      LGPL 2.1+                    licenses/libiconv/  (version 1.19.1; its source, exactly as
                      MSYS2 compiles it, is attached to the release — see below — and LGPL lets you relink
                      or replace it)
  avcodec-63.dll      LGPL 2.1+                    licenses/ffmpeg.COPYING.LGPLv2.1
  avformat-63.dll     LGPL 2.1+                    licenses/ffmpeg.COPYING.LGPLv2.1
  avutil-61.dll       LGPL 2.1+                    licenses/ffmpeg.COPYING.LGPLv2.1
  swscale-10.dll      LGPL 2.1+                    licenses/ffmpeg.COPYING.LGPLv2.1
  libopus-0.dll       BSD 3-clause                 licenses/opus-COPYING  (version 1.6.1)
  libshaderc_shared.dll  Apache 2.0                licenses/shaderc-LICENSE  (it also bundles glslang and
                      SPIRV-Tools, Apache 2.0 as well: licenses/glslang-LICENSE.txt, spirv-tools-LICENSE)
  libgcc_s_seh-1.dll  GPL 3 + GCC Runtime Library Exception   licenses/gcc.COPYING.RUNTIME (the exception),
                      licenses/gcc.COPYING3 (the GPL). The exception lets this package ship the compiled
                      runtime without GPL obligations on the rest of the package.
  libstdc++-6.dll     GPL 3 + GCC Runtime Library Exception   as above
  libwinpthread-1.dll MIT                          licenses/winpthreads-COPYING
Vulkan's loader (vulkan-1.dll) is not in this folder: Windows gets it with the graphics driver, as every
Vulkan program does. The game also links Vulkan pieces statically (volk, MIT: runtime/volk.h in the source
repository; Vulkan Memory Allocator, MIT; Dear ImGui, MIT: licenses/imgui.txt; SMAA, MIT: licenses/smaa.txt;
AMD FidelityFX Super Resolution 1, MIT).

Everything else that goes inside
--------------------------------
  fonts/Baloo2-SemiBold.ttf, DejaVuSans.ttf  SIL OFL 1.1 / free   licenses/Baloo2-OFL.txt, licenses/DejaVu.txt
  pmtokgen/ (the game-code generator):
    Python 3.12            PSF 2.0       licenses/python/python.txt
    Capstone               BSD 3-clause  licenses/python/capstone.txt  (version 5.0.9)
    lz4                    BSD 2-clause  licenses/python/lz4.txt  (version 4.4.5)
    Unicorn                GPL 2.0       licenses/python/unicorn.txt  (version 2.1.4)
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
