#!/usr/bin/env bash
# Which thread runtime/kernel.c wakes, and what CancelSynchronization ends (tests/test_wait_order.c). No game needed.
#   bash tests/test_wait_order.sh                      (Windows: from the MSYS2 UCRT64 shell)
#   KERNEL_C=path/to/kernel.c bash tests/test_wait_order.sh   (the same test against another kernel.c)
set -euo pipefail
cd "$(dirname "$0")/.."
out=build/tests
mkdir -p "$out/tmp"
flags=(-O2 -g -fno-strict-aliasing -Wall -Wno-unused-function -DEOW_RUNTIME -Iruntime)
native() { echo "$1"; }
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*)
    native() { cygpath -m "$1"; }
    flags+=(-D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS -D_CRT_RAND_S -DWIN32_LEAN_AND_MEAN -DNOMINMAX)
    TMP="$(native "$PWD/$out/tmp")"  # (the compiler's temporary files stay with the build)
    export TMP TEMP="$TMP" TMPDIR="$TMP" ;;
esac
if [ -n "${KERNEL_C:-}" ]; then flags+=("-DKERNEL_SRC=\"$(native "$(realpath "$KERNEL_C")")\""); fi
"${CC:-clang}" "${flags[@]}" tests/test_wait_order.c -o "$out/test_wait_order" -lpthread
failed=0
for t in order signal cancel last-instant stress; do
    timeout 60 "$out/test_wait_order" "$t" || { echo "FAILED: $t (exit $?)"; failed=1; }
done
exit $failed
