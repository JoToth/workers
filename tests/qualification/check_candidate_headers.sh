#!/usr/bin/env bash
# Exact reviewed candidate header inventory, not a cross-version ABI proof.
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
[[ $# == 1 ]] || { echo "Usage: $0 CANDIDATE_SOURCE" >&2; exit 2; }
candidate=$(cd "$1" && pwd -P)
reference="$root/tests/compat/fixtures/epoch1-candidate-headers.sha256"
[[ -s $reference && -d $candidate/include/Workers ]] || { echo 'FAIL: missing candidate header reference or include tree' >&2; exit 1; }
# Compare the entire inventory, including additions. A changed candidate needs
# an explicit reviewed reference update; never regenerate it in a gate.
actual=$(mktemp); trap 'rm -f -- "$actual"' EXIT
(cd "$candidate" && find include/Workers -type f -print0 | sort -z | xargs -0 -r sha256sum) > "$actual"
if ! diff -u "$reference" "$actual"; then
  echo 'FAIL: unreviewed candidate public header change' >&2; exit 1
fi
printf 'PASS: epoch-1 candidate header inventory (%s files); not a released ABI baseline\n' "$(wc -l < "$actual")"
