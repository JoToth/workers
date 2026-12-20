#!/usr/bin/env bash
# Ordinary-user installed consumer controls. No policy changes or owner fixture.
set -euo pipefail
export LC_ALL=C
[[ $# == 1 && $EUID != 0 ]] || { echo 'Ordinary user and APP required' >&2; exit 2; }
app=$(realpath -e -- "$1")
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
fail(){ printf 'FAIL: %s (exit=%s)\n' "$1" "$rc" >&2; cat "$tmp/stdout" "$tmp/stderr" >&2; exit 1; }
run(){ local cwd; cwd=$(mktemp -d "$tmp/cwd-XXXXXXXX"); rc=0; (cd "$cwd"; timeout --kill-after=2s 20s "$app" "$@") >"$tmp/stdout" 2>"$tmp/stderr" || rc=$?; }
for attempt in 1 2 3; do
  run --seccomp-only
  [[ $rc == 0 && $(<"$tmp/stdout") == 'policy=seccomp-only seccomp_denied=1 child_reaped=1' && ! -s $tmp/stderr ]] || fail 'explicit seccomp'
done
printf 'PASS: repeated explicit seccomp\n'
run
if [[ $rc == 0 ]]; then
  [[ $(<"$tmp/stdout") == 'policy=resource-and-seccomp seccomp_denied=1 child_reaped=1' && ! -s $tmp/stderr ]] || fail 'default policy success'
  echo 'OBSERVED: authorized in-place bootstrap completed; not external authority evidence'
else
  [[ $rc == 1 && ! -s $tmp/stdout ]] && grep -Fq 'delegated startup refused; rollback errno=0' "$tmp/stderr" && grep -Fq 'required resource policy unavailable; no workload launched' "$tmp/stderr" || fail 'default policy refusal'
  echo 'OBSERVED: required resource policy refused before workload; no downgrade'
fi
run --unknown
[[ $rc == 2 && ! -s $tmp/stdout ]] && grep -Fq 'Usage:' "$tmp/stderr" || fail 'unknown option'
run --seccomp-only unexpected
[[ $rc == 2 && ! -s $tmp/stdout ]] && grep -Fq 'Usage:' "$tmp/stderr" || fail 'extra argument'
echo 'PASS: normal secure worker controls (4/4 groups)'
