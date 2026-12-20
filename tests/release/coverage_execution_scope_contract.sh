#!/usr/bin/env bash
# Real gcov fixture: production header code instantiated only by an execution
# test must be included, but the test's own lines must not enter the denominator.
set -euo pipefail
reporter=${1:?gcov reporter required}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
root="$tmp/root"; build="$tmp/build"
for location in tests/execution tests tests/process tests/domain; do
obj="$build/$location/CMakeFiles/fixture.dir"
rm -rf "$build"
mkdir -p "$root/include/Workers" "$root/src" "$obj" "$tmp/report"
cat > "$root/include/Workers/fixture.hpp" <<'CPP'
#pragma once
inline int f(bool value) {
    if (value) {
        return 1;
    }
    return 2;
}
CPP
cat > "$root/test.cpp" <<'CPP'
#include <Workers/fixture.hpp>
int main(int argc, char**) {
    return f(true) == 1 && (argc == 1 || f(false) == 2) ? 0 : 1;
}
CPP
c++ -O0 --coverage -I"$root/include" -c "$root/test.cpp" -o "$obj/test.cpp.o"
c++ --coverage "$obj/test.cpp.o" -o "$tmp/test"
"$tmp/test"
run_report() {
  "$reporter" "$root" "$build" "$tmp/report/raw" "$tmp/report/COVERAGE.md" "$tmp/report/uncovered.tsv" "$tmp/report/gcov.log"
}
rc=0; run_report > "$tmp/red.log" 2>&1 || rc=$?
[[ $rc == 1 ]] || { cat "$tmp/red.log"; exit 1; }
grep -Eq '^include/Workers/fixture.hpp[[:space:]]+6[[:space:]]+return 2;' "$tmp/report/uncovered.tsv"
! grep -q 'test.cpp' "$tmp/report/uncovered.tsv"
! grep -q 'test.cpp' "$tmp/report/COVERAGE.md"
# A second report in the same directory must not append stale misses.
cp "$tmp/report/uncovered.tsv" "$tmp/first.tsv"
rc=0; run_report > "$tmp/red-repeat.log" 2>&1 || rc=$?
[[ $rc == 1 ]]
cmp "$tmp/first.tsv" "$tmp/report/uncovered.tsv"
"$tmp/test" both
run_report > "$tmp/green.log" 2>&1 || { cat "$tmp/green.log"; exit 1; }
grep -q 'Coverage gate PASSED' "$tmp/green.log"
[[ ! -s "$tmp/report/uncovered.tsv" ]]
done
echo 'PASS: execution, legacy, process and domain production header coverage red/green, test source excluded (real gcov fixtures)' 
