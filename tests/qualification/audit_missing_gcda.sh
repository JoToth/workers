#!/usr/bin/env bash
# Independent fail-closed missing execution data audit using classic gcov.
set -euo pipefail
export LC_ALL=C
[[ $# == 2 && -d $1 && -d $2 ]] || { echo 'FAIL: missing source or build directory' >&2; exit 2; }
build=$(realpath -- "$2")
scratch=$(mktemp -d); trap 'rm -rf -- "$scratch"' EXIT
find "$build" -type f -name '*.gcno' \( -path '*/CMakeFiles/Workers.dir/*' -o -path '*/CMakeFiles/workers_process.dir/*' -o -path '*/CMakeFiles/workers_policy_launcher.dir/*' -o -path '*/CMakeFiles/workers_isolation_launcher.dir/*' \) -print0 | sort -z > "$scratch/notes"
mapfile -d '' -t notes < "$scratch/notes"
(( ${#notes[@]} > 0 )) || { echo 'FAIL: no instrumented production .gcno objects' >&2; exit 2; }
missing=0; errors=0
for note in "${notes[@]}"; do
  [[ ! -f ${note%.gcno}.gcda ]] || continue
  missing=$((missing+1)); work="$scratch/$missing"; mkdir "$work"
  rel=${note#"$build"/}
  # The explicit verdict AND absence of generated executable line records are required.
  if ! (cd "$work" && timeout 30 gcov -p "$note" >gcov.stdout 2>gcov.stderr); then
    echo "FAIL: $rel: gcov failed or timed out" >&2; errors=$((errors+1)); continue
  fi
  if [[ $(grep -Fxc 'No executable lines' "$work/gcov.stdout" || true) != 1 ]] ||
     grep -q '^Lines executed:' "$work/gcov.stdout" ||
     [[ -n $(find "$work" -name '*.gcov' -type f -print -quit) ]]; then
    echo "FAIL: $rel: missing .gcda has executable lines or ambiguous gcov output" >&2; errors=$((errors+1)); continue
  fi
  echo "PASS: $rel: zero executable lines"
done
if (( errors )); then echo "Coverage missing .gcda audit FAILED: $errors/$missing objects" >&2; exit 1; fi
printf 'Coverage missing .gcda audit PASSED: %d missing objects, zero executable lines\n' "$missing"
