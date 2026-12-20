#!/usr/bin/env bash
# Installed entry point only; refusal is never host success.
set -euo pipefail
export LC_ALL=C
[[ $# == 1 || ( $# == 2 && $2 == --controls-only ) ]] || exit 2
app=$(realpath -e -- "$1"); mode=${2:-host}
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
fail(){ printf 'FAIL: %s (exit=%s)\n' "$1" "$rc" >&2; cat "$tmp/stdout" "$tmp/stderr" >&2; exit 1; }
run(){ local cwd; cwd=$(mktemp -d "$tmp/cwd-XXXXXXXX"); rc=0; (cd "$cwd"; timeout --kill-after=2s 30s "$app" "$@") >"$tmp/stdout" 2>"$tmp/stderr" || rc=$?; }
run --seccomp-only
[[ $rc == 0 && $(<"$tmp/stdout") == 'policy=seccomp-only seccomp_denied=1 child_reaped=1' && ! -s $tmp/stderr ]] || fail 'explicit seccomp'
for option in --unknown --internal-worker; do
  run "$option"; [[ $rc == 2 && ! -s $tmp/stdout ]] && grep -Fq 'Usage:' "$tmp/stderr" || fail 'CLI refusal'
done
run --seccomp-only extra
[[ $rc == 2 && ! -s $tmp/stdout ]] && grep -Fq 'Usage:' "$tmp/stderr" || fail 'extra argument'
attempts=2; [[ $mode == host ]] || attempts=1
for ((i=0;i<attempts;i++)); do
  run
  printf 'Default launch exit=%s\n' "$rc"; cat "$tmp/stdout" "$tmp/stderr"
  if [[ $mode == --controls-only && $rc != 0 ]]; then
    # Do not mistake timeout or signal termination for policy refusal.
    [[ $rc -gt 0 && $rc -lt 124 && ! -s $tmp/stdout ]] && grep -q '[^[:space:]]' "$tmp/stderr" || fail 'local refusal'
  else
    [[ $rc == 0 && $(<"$tmp/stdout") == 'policy=resource-and-seccomp seccomp_denied=1 child_reaped=1' ]] || fail 'default policy'
  fi
done
printf 'PASS: systemd entry-point controls (3/3 groups; mode=%s)\n' "$mode"
