#!/usr/bin/env bash
# Run CTest once; retain its real status and reject incomplete feature evidence.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
(( $# >= 2 )) || { echo 'Usage: run_qualification_ctest.sh LOG CTEST_ARGS...' >&2; exit 2; }
log=$1; shift
phase=full
if [[ ${1:-} == --phase ]]; then
  (( $# >= 3 )) || exit 2
  phase=$2; shift 2
fi
mkdir -p -- "$(dirname -- "$log")"
# CTest can exit zero even when mandatory tests were skipped. Do not equate
# its success with qualification; use the same validator in every full gate.
export LC_ALL=C
# cppdeps v1.0 recreates its private Git fixture on each run but retains
# previous checkouts and lockfiles. Reset only that fixture before every
# qualification CTest invocation, including repeated sanitizer/stress runs.
test_dir=''
args=("$@")
for ((i=0; i+1<${#args[@]}; ++i)); do
  if [[ ${args[i]} == --test-dir ]]; then
    test_dir=${args[i+1]}
    ((i+=1))
  fi
done
if [[ -n "$test_dir" && -f "$test_dir/CTestTestfile.cmake" &&
      -d "$test_dir/_deps/cppdeps-build/tmp" ]]; then
  rm -rf -- "$test_dir/_deps/cppdeps-build/tmp"
  printf '%s\n' "Reset cppdeps qualification fixture: $test_dir/_deps/cppdeps-build/tmp"
fi
ctest "$@" |& tee "$log"
"$root/tests/qualification/check_release_execution_evidence.sh" "$log" "$phase"
