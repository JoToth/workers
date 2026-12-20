#!/usr/bin/env bash
# Replay original, unedited host evidence. A failed historical gate stays failed.
set -euo pipefail
[[ $# == 2 ]] || exit 2
validator=$(realpath "$1"); archive=$(realpath "$2")
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
base=build/r06c-native-reports/r06c-native-XMe4E8r5
for name in asan.log tsan.log asan-LastTest.log tsan-LastTest.log tsan-kernel-LastTest.log; do
    tar -xOzf "$archive" "$base/$name" > "$tmp/$name"
    [[ -s $tmp/$name ]] || exit 1
done
"$validator" historical-asan "$tmp/asan.log" > "$tmp/check.log"
"$validator" historical-tsan "$tmp/tsan.log" > "$tmp/check.log"
"$validator" --lasttest historical-kernel "$tmp/tsan-kernel-LastTest.log" > "$tmp/check.log"
for kind in asan tsan; do
    number=900; [[ $kind != tsan ]] || number=935
    rc=0
    "$validator" --lasttest "historical-$kind" "$tmp/$kind-LastTest.log" > "$tmp/rejected.log" 2>&1 || rc=$?
    [[ $rc == 1 ]] || { echo 'FAIL: retained negative host evidence accepted'; exit 1; }
    # Capture the literal negative diagnostics, never emit them into a passing outer sanitizer log.
    grep -Fxq "FAIL: sanitizer diagnostic: $tmp/$kind-LastTest.log:$number: WARNING: ThreadSanitizer:" "$tmp/rejected.log" || { echo 'FAIL: missing exact retained diagnostic location'; exit 1; }
done
printf 'PASS: original sanitizer evidence replay contracts (5/5; historical failed LastTest logs remain rejected)\n'
