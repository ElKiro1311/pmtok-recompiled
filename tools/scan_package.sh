#!/bin/bash
# tools/scan_package.sh <folder>: checks what a package or an installed copy carries. Prints the number of matches
# for each pattern (personal data, keys, game files) and exits 1 if anything must not be there was found.
# tools/package_windows.sh runs it on the staged folder; run it by hand on an unzipped copy too.
# The scan itself lives in tools/scan_package.py (standard library only, one program for every file);
# this entry point stays so existing callers do not notice the change. LOCAL_SCAN is passed through.
set -uo pipefail
if command -v python >/dev/null 2>&1; then PY=python; else PY=py; fi
exec "$PY" "$(dirname "$0")/scan_package.py" "$@"
