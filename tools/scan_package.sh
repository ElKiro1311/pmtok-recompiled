#!/bin/bash
# tools/scan_package.sh <folder>: checks what a package or an installed copy carries. Prints the number of matches
# for each pattern (personal data, keys, game files) and exits 1 if anything must not be there was found.
# tools/package_windows.sh runs it on the staged folder; run it by hand on an unzipped copy too.
# EVERY file is scanned, text and binary (.exe/.dll/.lib/.obj/.a/.pyd included), in ASCII and in UTF-16LE:
# compilers and linkers bake absolute paths of the build machine into object files (a real leak: the shipped
# zig toolchain's runtime libraries carried the build folder's paths inside), and grep -I or an .exe/.dll
# allowlist does not see those. Each file's strings (both encodings) are dumped once and every pattern reads
# the dumps. The only accepted exceptions are third-party strings whose content is proven harmless (below).
set -uo pipefail
S=${1:?usage: tools/scan_package.sh <folder>}
fail=0
# Personal patterns (this account, this machine, private names) come from local.scan next to the
# repository root: it is not tracked (see .gitignore), so the public tree carries no one's names.
# local.scan.example documents the format. Generic patterns (C:\Users, @gmail, ...) live below.
LOCAL=${LOCAL_SCAN:-$(dirname "$(dirname "$0")")/local.scan}
PERSONAL=""
if [ -f "$LOCAL" ]; then
    PERSONAL=$(sed 's/#.*//; s/[[:space:]]\+/ /g; s/^ //; s/ $//' "$LOCAL" | grep -v '^$' | tr '\n' '|' | sed 's/|$//')
fi
pat() {  # pat <generic-regex>: pattern = personal ones (if any) OR the generic one; never ends in |
    if [ -n "$1" ] && [ -n "$PERSONAL" ]; then printf '%s|%s' "$PERSONAL" "$1"
    elif [ -n "$1" ]; then printf '%s' "$1"
    else printf '%s' "$PERSONAL"; fi
}

D=$(mktemp -d)
trap 'rm -rf "$D"' EXIT
i=0
while IFS= read -r -d '' f; do
    i=$((i + 1))
    { strings -a "$f" 2>/dev/null; strings -a -e l "$f" 2>/dev/null; } > "$D/$i"
    printf '%s' "${f#$S/}" > "$D/$i.name"
done < <(find "$S" -type f -print0 | sort -z)
echo "scan: $S ($i files dumped, ASCII + UTF-16LE)"

check() {  # check <label> <pattern> [third-party-regex to ignore] [warn]
    local n=0 f m
    for f in "$D"/[0-9]*; do
        case ${f##*/} in *[!0-9]*) continue ;; esac  # (the dumps are pure digits; every *.name carries letters)
        m=$(grep -E "$2" "$f") || true
        [ -n "$m" ] || continue
        if [ -n "${3:-}" ]; then m=$(printf '%s\n' "$m" | grep -vE "$3") || true; fi
        [ -n "$m" ] || continue
        n=$((n + 1)); echo "    $(cat "$f.name")"
    done
    printf '  %-34s %4d files\n' "$1" "$n"
    [ "$n" -gt 0 ] && [ "${4:-}" = warn ] || { [ "$n" -gt 0 ] && fail=1; }
}

[ -n "$PERSONAL" ] || echo "scan: (local.scan not found next to the repository: only the generic patterns run)"
# Third-party strings proven to belong to the stock binaries, not to a build machine here:
#   C:\Users\Barney            python312.dll's pathlib doctest example
#   PyFile_OpenCode...         CPython's io module C API (python312.dll)
#   D:\a\_work\1\s, D:\a\1\    Microsoft's and python.org's CI roots (VCRUNTIME140*.dll, python312.dll, *.pyd)
#   D:\a\unicorn\              the unicorn PyPI sdist's CI root (unicorn.dll)
#   D:/W/B/src/mingw-w64       MSYS2's mingw-w64 CRT source root (libshaderc_shared.dll)
# The D: pattern requires a real path tail (a drive letter alone or code bytes like D:\:(L are not paths).
check "account / machine name"        "$(pat 'C:[\\/]+Users[\\/][A-Za-z0-9_-]+[\\/]|/c/Users/')" 'PyFile_OpenCode|PyFile_SetOpenCodeHook|C:[/\\]+Users[/\\]+Barney'
check "absolute paths (C:\\Users, D:)" 'C:[\\/]+Users[\\/]|D:[\\/][A-Za-z0-9_. -]{5,}|/c/Users/' 'C:[/\\]+Users[/\\]+Barney|D:[\\/]a[\\/](_work|1|unicorn)[\\/]|D:[\\/]W[\\/]B[\\/]src[\\/]mingw-w64'
check "keys and packages"             'prod\.keys|title\.keys|\bkeys\.txt|\.nsp\b|\.xci\b|\.nca\b'
check "game asset names"              '\.(bfres|bntx|bfstm|bfsha|msbt|sarc|bffnt)\b'
check "development process"           'player [0-9]|the owner' '' warn

n=$(find "$S" -type d \( -name exefs -o -name romfs \) 2>/dev/null | wc -l)
printf '  %-34s %4d\n' "game folders (exefs/, romfs/)" "$n"; [ "$n" -gt 0 ] && fail=1
n=$(stat -c %s "$S"/data/pipe_keys3.bin 2>/dev/null || echo 0)
printf '  %-34s %4d bytes (fingerprints, documented in the README)\n' "data/pipe_keys3.bin" "$n"

if [ "$fail" = 0 ]; then echo "scan: nothing to remove"; else echo "scan: SOMETHING MUST NOT BE THERE (see above)"; fi
exit "$fail"
