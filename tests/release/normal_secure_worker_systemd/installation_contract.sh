#!/usr/bin/env bash
# Real packaging-boundary controls, exact exit/stdout and diagnostics.
set -euo pipefail
[[ $# == 2 ]] || exit 2
build=$(realpath -e "$1"); installed=$(realpath -e "$2")
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
run(){ local cwd=$1 expected=$2 out=$3 diagnostic=$4 rc=0; shift 4
  (cd "$cwd"; timeout 30s "$@") >"$tmp/out" 2>"$tmp/err" || rc=$?
  [[ $rc == "$expected" ]] && cmp -s "$tmp/out" <(printf '%s' "$out") || { cat "$tmp/out" "$tmp/err" >&2; return 1; }
  if [[ -n $diagnostic ]]; then grep -Fq "$diagnostic" "$tmp/err"; else [[ ! -s $tmp/err ]]; fi
}
run "$(dirname "$build")" 1 '' 'installed workload unavailable' "$build"
run "$(dirname "$build")" 1 '' 'installed workload unavailable' "$build" --seccomp-only
mkdir -p "$tmp/prefix/bin" "$tmp/prefix/libexec/workers-normal-secure-worker"
cp -p "$installed" "$tmp/prefix/bin/normal_secure_worker"
printf 'non-executable test fixture\n' > "$tmp/prefix/libexec/workers-normal-secure-worker/normal_secure_worker_payload"
chmod 600 "$tmp/prefix/libexec/workers-normal-secure-worker/normal_secure_worker_payload"
run "$tmp/prefix" 1 '' 'startup executable failed' "$tmp/prefix/bin/normal_secure_worker" --seccomp-only
expected=$'policy=seccomp-only seccomp_denied=1 child_reaped=1\n'
run "$(dirname "$installed")" 0 "$expected" '' "$installed" --seccomp-only
run "$tmp" 0 "$expected" '' "$installed" --seccomp-only
printf 'PASS: installation boundary controls (4/4 groups, 5 executions)\n'
