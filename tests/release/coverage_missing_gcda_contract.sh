#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
compile() {
 local target=$1 name=$2 code=$3
 mkdir -p "$tmp/source/src" "$tmp/build/CMakeFiles/$target.dir/src"
 printf '%s\n' "$code" > "$tmp/source/src/$name.cpp"
 "${CXX:-g++}" -std=c++20 -O0 --coverage -c "$tmp/source/src/$name.cpp" -o "$tmp/build/CMakeFiles/$target.dir/src/$name.cpp.o"
}
reset(){ rm -rf "$tmp/source" "$tmp/build"; mkdir -p "$tmp/source" "$tmp/build"; }
audit(){ "$root/tests/qualification/audit_missing_gcda.sh" "$tmp/source" "$tmp/build" >"$tmp/out" 2>&1; }
reject(){ if audit; then cat "$tmp/out"; echo 'FAIL: false positive' >&2; exit 1; fi; }
reset; compile Workers registry 'namespace fixture {}'; audit; grep -q 'zero executable lines' "$tmp/out"
reset; compile Workers worker 'int worker() { return 7; }'; reject; grep -q 'worker.cpp' "$tmp/out"
reset; compile workers_process process 'int process() { return 1; }'; reject; grep -q 'process.cpp' "$tmp/out"
reset; reject
reset; compile workers_tests test 'int test_main() { return 2; }'; compile Workers registry 'namespace fixture {}'; audit
printf 'PASS: missing-gcda contracts (5/5)\n'
