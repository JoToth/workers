#!/usr/bin/env bash
# Test the exact awk source-reading expression used by gcov_report.sh.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)"
source_file='src/process/process_worker.cpp'
# The production source has evolved since the original line-88 diagnostic.
# Locate its unique semantic anchor independently of the awk reader.
anchor='unable to start process observation'
expected="$(grep -nF -- "$anchor" "$root/$source_file" | cut -d: -f1)"
[[ "$expected" =~ ^[1-9][0-9]*$ ]] || { echo 'Missing or ambiguous source anchor' >&2; exit 1; }
awk -v root="$root" -v path="$source_file" -v expected="$expected" -v anchor="$anchor" '
BEGIN {
  n=0
  while ((getline line < (root "/" path)) > 0) {
    ++n
    if (n == expected) {
      resolved=line
      if (line !~ /catch[[:space:]]*\(/ || index(line, anchor) == 0) exit 1
      found=1
    }
  }
  close(root "/" path)
  if (!found || n < expected) exit 1
  print "gcov source-line resolution PASS: " path ":" expected ": " resolved
}'
