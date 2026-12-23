#!/bin/bash
# tests/test_host_language.sh — "Auto" takes the game's language from the system's list. Compiles the choice alone
# (runtime/host_language.c: no SDL, no environment) and runs it through the table of tests/test_host_language.c.
# Needs clang (MSYS2 UCRT64 on Windows).
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
T=$(mktemp -d "$PWD/build/test_host_language.XXXXXX")
trap 'rm -rf "$T"' EXIT
# (the compiler's temporary files too: in the build folder, whatever TMP the caller has)
export TMPDIR="$T" TMP="$(cygpath -w "$T" 2>/dev/null || echo "$T")"
export TEMP="$TMP"

clang -O1 -Wall -Wextra -Werror -Iruntime runtime/host_language.c tests/test_host_language.c -o "$T/test.exe"
# the game's own codes, from where the settings keep them ("auto" is not one)
CODES=$(sed -n '/g_language_codes\[N_LANGUAGES\] = {/,/};/p' runtime/settings.c | grep -o '"[^"]*"' | tr -d '"' |
    grep -v '^auto$')
# shellcheck disable=SC2086
"$T/test.exe" $CODES
