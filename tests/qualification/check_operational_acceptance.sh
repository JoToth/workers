#!/usr/bin/env bash
# Independent installed API and real deployment gates; no stale latest-report reuse.
set -euo pipefail
umask 077
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
report_root="$root/build/operational-reports"
mkdir -p -- "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
names=(installed-api deployment)
states=(SKIPPED SKIPPED)
codes=(- -)
contract=SKIPPED
finish() {
  local rc=$? i verdict=FAILED tmp
  trap - EXIT
  if (( rc == 0 )) && [[ "$contract" == PASS && "${states[*]}" == 'PASS PASS' ]]; then
    verdict=PASSED
  elif (( rc == 0 )); then rc=1; fi
  {
    printf 'Report contract: %s\n' "$contract"
    for i in "${!names[@]}"; do
      printf '%s %s (exit: %s, log: %s/%s.log)\n' "${states[$i]}" "${names[$i]}" "${codes[$i]}" "$run" "${names[$i]}"
      if [[ "${states[$i]}" == FAIL ]]; then tail -n 40 "$run/${names[$i]}.log"; fi
    done
    printf 'Overall: %s (exit: %d)\n' "$verdict" "$rc"
  } >> "$summary"
  tmp="$(mktemp "$report_root/.latest-XXXXXXXX")"
  cp -- "$summary" "$tmp"
  mv -f -- "$tmp" "$report_root/latest-summary.txt"
  cat -- "$summary"
  exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
printf 'Workers v1.0.0 integrated operational acceptance\nRun: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
[[ $# == 0 ]] || { echo 'Usage: tests/qualification/check_operational_acceptance.sh' >&2; exit 2; }
# The independent runners already require fresh prefixes and validate real evidence.
# Verify their current stdout (not shared latest files) as a second fail-closed check.
verify_api() {
  local log="$1" mode
  [[ $(grep -c '^PASS .* (exit: 0)$' "$log" || true) == 4 ]] || return 1
  for mode in core process tls combined; do
    [[ $(grep -Fxc "PASS $mode (exit: 0)" "$log" || true) == 1 ]] || return 1
  done
  [[ $(grep -c '^Overall:' "$log" || true) == 1 ]] && grep -Fxq 'Overall: PASSED' "$log"
}
verify_deployment() {
  local log="$1" label
  local labels=(
    'fresh Release installed library and smoke consumer'
    'fresh short-lived demo credentials and CRL'
    'systemd unit static verification'
    'installed mTLS FIFO replay and ProcessWorker lifecycle'
    'expected rejection: wrong-peer' 'expected rejection: revoked'
    'expected rejection: missing-crl' 'expected rejection: unsafe-key'
    'expected rejection: missing-child' 'expected rejection: missing-delegation'
    'expected rejection: invalid-delegation'
    'fresh transport startup after negative cases'
    'actual delegated systemd service and kernel enforcement')
  [[ $(grep -c '^PASS ' "$log" || true) == 13 ]] || return 1
  for label in "${labels[@]}"; do
    [[ $(grep -Fc "PASS $label (log: " "$log" || true) == 1 ]] || return 1
  done
  [[ $(grep -c '^Overall:' "$log" || true) == 1 ]] && grep -Fxq 'Overall: PASSED' "$log"
}
run_gate() {
  local i="$1" runner="$2" verifier="$3" rc=0 log
  log="$run/${names[$i]}.log"
  printf 'Checking %s (log: %s)\n' "${names[$i]}" "$log"
  states[$i]=RUNNING
  "$root/tests/qualification/$runner" > "$log" 2>&1 || rc=$?
  if (( rc == 0 )) && ! "$verifier" "$log"; then
    echo 'Invalid or incomplete current gate evidence' >> "$log"
    rc=1
  fi
  codes[$i]="$rc"
  if (( rc == 0 )); then states[$i]=PASS; else states[$i]=FAIL; fi
  printf '%s %s (exit: %s)\n' "${states[$i]}" "${names[$i]}" "$rc"
  return "$rc"
}
# This tests isolated copies with fixture runners, never the real gates or their logs.
if bash "$root/tests/release/operational_summary_contract.sh" > "$run/report-contract.log" 2>&1; then
  contract=PASS
else
  contract=FAIL
  cat "$run/report-contract.log" >&2
  exit 1
fi
run_gate 0 check_installed_api.sh verify_api
run_gate 1 check_deployment.sh verify_deployment
