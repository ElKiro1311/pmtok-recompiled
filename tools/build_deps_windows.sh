#!/bin/bash
# make deps-windows (MSYS2 UCRT64 shell): what the shipped Windows build links against instead of MSYS2's packages,
# built from pinned sources. MSYS2's FFmpeg is a GPLv3 build (x264, x265, xvid, ...); the release uses an LGPL-only
# FFmpeg with just what the game's movies need - WebM: VP9 video + Vorbis audio, plus VP8 / Opus / H.264 / AAC in
# WebM or MP4 (the same configuration as tools/build_deps_macos.sh) - and swscale. SDL3 (zlib licence) and the
# compiler runtime DLLs still come from MSYS2.
# Needs: the packages from tools/setup_windows.ps1 (clang, make, nasm). Skipped when its output exists (delete the
# target folder to redo). Two path rules, because FFmpeg keeps both inside its DLLs:
#   - the build tree cannot live in a folder with a space (FFmpeg's configure does not accept one);
#   - --prefix is neutral and the real install happens with DESTDIR, so no path of this machine ships.
# The target folder is $DEPS_WIN_DIR (e.g. C:/pmtok-deps) or build/deps-win; build/deps-win cannot be used when the
# repository sits in a folder with a space: set DEPS_WIN_DIR then.
set -euo pipefail
# clang's driver and FFmpeg's configure both need a native temp dir: an MSYS /tmp makes clang die
# with "Cannot create temporary file in C:\WINDOWS\: Permission denied" and configure loses the
# backslashes of a Windows path (C:msys64tmp), so give them all a mixed one (C:/msys64/tmp). The
# same reason the Makefile's dist recipe exports TMP/TEMP.
TMP="$(cygpath -m /tmp)" TEMP="$(cygpath -m /tmp)" TMPDIR="$(cygpath -m /tmp)"
export TMP TEMP TMPDIR
cd "$(dirname "$0")/.."
P=${DEPS_WIN_DIR:-$PWD/build/deps-win}
case $P in
    *" "*) echo "deps-win: target '$P' has a space (FFmpeg's configure refuses it); set DEPS_WIN_DIR=C:/pmtok-deps" >&2; exit 1 ;;
esac
P=${P%/}
S=$P/src
mkdir -p "$S"
JOBS=$(nproc)
NEUTRAL=/opt/pmtok-recomp-deps  # (FFmpeg's --prefix: never used at run time, the DLLs sit next to the exe)

fetch() {  # url sha256 file
    [ -f "$S/$3" ] || curl -fsSL -o "$S/$3.part" "$1" && { [ -f "$S/$3" ] || mv "$S/$3.part" "$S/$3"; }
    echo "$2  $S/$3" | sha256sum -c --quiet
}
unpack() { rm -rf "$S/$2" && mkdir -p "$S/$2" && (cd "$S/$2" && tar -xf "$(cygpath -u "$S/$1")" --strip-components 1); }

fetch https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz \
      8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e ffmpeg-9.0.2.tar.xz

if [ ! -f "$P/lib/libavcodec.dll.a" ]; then
    unpack ffmpeg-9.0.2.tar.xz ffmpeg
    # A bash array, not a string: a quoted configure line turned into ONE argument here, and
    # configure then built the default full static FFmpeg.
    CONFIGURE_ARGS=(--prefix="$NEUTRAL" --cc=clang --cxx=clang++ --arch=x86_64 --target-os=mingw32
        --enable-shared --disable-static
        --disable-autodetect --disable-programs --disable-doc --disable-network --disable-avdevice --disable-avfilter
        --disable-swresample --disable-everything
        --enable-protocol=file --enable-demuxer=matroska,mov
        --enable-decoder=vp9,vp8,vorbis,opus,h264,aac --enable-parser=vp9,vp8,vorbis,opus,h264,aac)
    (cd "$S/ffmpeg" && ./configure "${CONFIGURE_ARGS[@]}" \
        && make -j"$JOBS" && rm -rf "$S/ffmpeg-root" && make install DESTDIR="$S/ffmpeg-root")
    cp -R "$S/ffmpeg-root$NEUTRAL"/. "$P"/
    sed -i "s|$NEUTRAL|$P|g" "$P"/lib/pkgconfig/lib{avformat,avcodec,avutil,swscale}.pc  # (pkg-config: the real place)
    cp "$S/ffmpeg/COPYING.LGPLv2.1" "$P/"
    printf '%s\n' "ffmpeg's configure line:" "${CONFIGURE_ARGS[*]}" > "$P/ffmpeg-build.txt"
fi
if [ "${CI:-}" != true ]; then  # (no path of this machine inside: FFmpeg's configure line; not on CI: no one's paths)
    for f in "$P"/bin/*.dll; do
        ! grep -qaiF -e "$PWD" -e "$(cygpath -m "$PWD")" -e "$(cygpath -w "$PWD")" "$f" || { echo "$f holds a path of this machine"; exit 1; }
    done
fi
grep -q 'GPL version 3\|--enable-gpl' "$P/lib/pkgconfig/libavcodec.pc" && { echo "deps-win: FFmpeg is not LGPL"; exit 1; }
echo "deps-win: $(ls "$P"/bin/*.dll | xargs -n1 basename | tr '\n' ' ')"
