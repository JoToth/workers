#!/usr/bin/env bash
# Historical source delta report only. Never load a new ABI into an old binary.
set -euo pipefail
export LC_ALL=C
[[ $# == 1 ]] || { echo "Usage: $0 /path/to/extracted/historical/repository" >&2; exit 2; }
baseline=$(cd "$1" && pwd -P)
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
[[ $baseline != "$root" && -d $baseline/include/Workers ]] || { echo 'FAIL: independent historical source tree required' >&2; exit 2; }
rc=0
diff -ru "$baseline/include/Workers" "$root/include/Workers" || rc=$?
(( rc <= 1 )) || exit "$rc"
printf 'Historical source delta reported (diff status %s). Not an ABI or source-compatibility pass.\\n' "$rc"
printf 'Run check_native_abi.sh for the epoch-1 candidate installed-package gate.\\n'
