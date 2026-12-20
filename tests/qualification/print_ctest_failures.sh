#!/usr/bin/env bash
# Reprint only failing CTest output at the *end* of a coverage run. This is
# especially useful when a deployment bot displays only the last log lines.
set -euo pipefail
build="${1:?CTest build directory required}"
failures="$build/Testing/Temporary/LastTestsFailed.log"
log="$build/Testing/Temporary/LastTest.log"
if [[ ! -s "$failures" || ! -f "$log" ]]; then
  echo 'CTest: failed-test details unavailable; inspect Testing/Temporary/LastTest.log.'
  exit 0
fi
printf '\n=== Failed CTest case details (from LastTest.log; no reruns) ===\n'
while IFS=: read -r number name; do
  [[ -n "$number" && -n "$name" ]] || continue
  printf '\nFAILED %s (%s)\n' "$name" "$number"
  # The CTest log has separate 'Test:' and 'Output:' sections for each test.
  # Stop before the next test, and do not replay unrelated or passing outputs.
  details="$(awk -v wanted="$name" '
    /^[0-9]+\/[0-9]+ Test: / {
      actual = $0
      sub(/^.* Test: /, "", actual)
      active = (actual == wanted)
      inside = 0
      next
    }
    active && /^Output:$/ { inside = 1; next }
    active && /^<end of output>$/ { exit }
    active && inside { print }
  ' "$log" | tail -n 120)"
  if [[ -n "$details" ]]; then
    printf '%s\n' "$details"
  else
    printf '%s\n' '(No captured test output; inspect the full CTest log.)'
  fi
done < "$failures"
