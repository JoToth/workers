#!/usr/bin/env bash
set -euo pipefail
[[ $# == 1 || ( $# == 2 && $2 == --controls-only ) ]] || exit 2
ref=$(realpath -e "$1"); tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
check(){ local mode=$1 diag=$2 rc=0 expected=''; shift 2
  timeout 30s "$@" "$ref" "$mode" >"$tmp/out" 2>"$tmp/err" || rc=$?
  [[ $mode != interrupt ]] || expected=$'policy=seccomp-only seccomp_denied=1 child_reaped=1\n'
  [[ $rc == 0 ]] && cmp -s "$tmp/out" <(printf '%s' "$expected") || { cat "$tmp/out" "$tmp/err" >&2; return 1; }
  mapfile -t messages < <(grep '^Normal Secure Worker:' "$tmp/err" || true)
  if [[ -z $diag ]]; then [[ ${#messages[@]} == 0 ]]; else [[ ${#messages[@]} == 1 && ${messages[0]} == "Normal Secure Worker: $diag ("* ]]; fi
  grep -Fxq "REFERENCE CONTROL: $mode; no remaining children" "$tmp/err"
  printf 'PASS: %s reference; exact outcome and child cleanup\n' "$mode"
}
check domain 'domain startup failed'
check launch 'required workload policy not enforced'
check interrupt ''
check timeout 'workload observation or cleanup failed'
if [[ $# == 1 ]]; then check root 'delegated root refused' systemd-run --user --scope --collect --quiet --property=Delegate=yes --; else echo 'LOCAL: delegated root reference NOT RUN'; fi
