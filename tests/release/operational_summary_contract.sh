#!/usr/bin/env bash
# Isolated fixture runners: never execute real deployment or installed API gates.
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
tmp=$(mktemp -d); trap 'rm -rf -- "$tmp"' EXIT
api=(); for mode in core process tls combined; do api+=("PASS $mode (exit: 0)"); done
labels=('fresh Release installed library and smoke consumer' 'fresh short-lived demo credentials and CRL' 'systemd unit static verification' 'installed mTLS FIFO replay and ProcessWorker lifecycle' 'expected rejection: wrong-peer' 'expected rejection: revoked' 'expected rejection: missing-crl' 'expected rejection: unsafe-key' 'expected rejection: missing-child' 'expected rejection: missing-delegation' 'expected rejection: invalid-delegation' 'fresh transport startup after negative cases' 'actual delegated systemd service and kernel enforcement')
deploy=(); for label in "${labels[@]}"; do deploy+=("PASS $label (log: /fixture/log)"); done
fixture(){
  local name=$1 expected=$2 api_rc=$3 deploy_rc=$4 test_rc=$5 f rc=0
  local -a aa=("${api[@]}") dd=("${deploy[@]}") runs
  case $name in
    missing-api) aa=("${api[@]:0:3}");;
    duplicate-api) aa=("${api[@]:0:3}" "${api[0]}");;
    missing-service) dd=("${deploy[@]:0:12}");;
    missing-negative) dd=("${deploy[@]:0:4}" "${deploy[@]:5}" "${deploy[0]}");;
  esac
  f="$tmp/$name"; mkdir -p "$f/tests/qualification" "$f/tests/release" "$f/build/operational-reports"
  cp "$root/tests/qualification/check_operational_acceptance.sh" "$f/tests/qualification/"
  printf 'exit %s\n' "$test_rc" > "$f/tests/release/operational_summary_contract.sh"
  { printf '#!/bin/bash\ncat << '\''EVIDENCE'\''\n'; printf '%s\n' "${aa[@]}" 'Overall: PASSED' EVIDENCE; printf 'exit %s\n' "$api_rc"; } > "$f/tests/qualification/check_installed_api.sh"
  { printf '#!/bin/bash\ncat << '\''EVIDENCE'\''\n'; printf '%s\n' "${dd[@]}" 'Overall: PASSED' EVIDENCE; printf 'exit %s\n' "$deploy_rc"; } > "$f/tests/qualification/check_deployment.sh"
  chmod +x "$f/tests/qualification/"*.sh
  echo 'STALE Overall: PASSED' > "$f/build/operational-reports/latest-summary.txt"
  timeout --kill-after=2s 10s "$f/tests/qualification/check_operational_acceptance.sh" > "$f/output" 2>&1 || rc=$?
  [[ $rc == "$expected" ]] || { cat "$f/output" >&2; return 1; }
  local summary="$f/build/operational-reports/latest-summary.txt"
  if grep -Fq STALE "$summary"; then echo "Stale report was retained" >&2; return 1; fi
  shopt -s nullglob; runs=("$f/build/operational-reports/"run-*); shopt -u nullglob
  [[ ${#runs[@]} == 1 ]]; cmp "$summary" "${runs[0]}/summary.txt"
  # The complete summary must be emitted, not merely persisted.
  tail -n "$(wc -l < "$summary")" "$f/output" | cmp - "$summary"
  case $name in
    success) grep -Fxq 'Overall: PASSED (exit: 0)' "$summary"; [[ $(find "${runs[0]}" -name '*.log' -type f -printf '%f\n' | sort) == $'deployment.log\ninstalled-api.log\nreport-contract.log' ]];;
    api-nonzero) grep -Fq 'FAIL installed-api (exit: 8' "$summary"; grep -Fq 'SKIPPED deployment' "$summary"; [[ ! -e ${runs[0]}/deployment.log ]];;
    deploy-nonzero) grep -Fq 'PASS installed-api' "$summary"; grep -Fq 'FAIL deployment (exit: 7' "$summary";;
    missing-api) grep -Fq 'Invalid or incomplete current gate evidence' "$summary";;
    duplicate-api) grep -Fq 'SKIPPED deployment' "$summary";;
    missing-service|missing-negative) grep -Fq 'FAIL deployment' "$summary";;
    contract-failure) grep -Fq 'Report contract: FAIL' "$summary"; grep -Fq 'SKIPPED installed-api' "$summary"; grep -Fq 'SKIPPED deployment' "$summary"; [[ $(find "${runs[0]}" -name '*.log' -type f -printf '%f\n') == report-contract.log ]];;
  esac
  printf 'PASS: operational summary fixture %s\n' "$name"
}
fixture success 0 0 0 0
fixture api-nonzero 8 8 0 0
fixture deploy-nonzero 7 0 7 0
fixture missing-api 1 0 0 0
fixture duplicate-api 1 0 0 0
fixture missing-service 1 0 0 0
fixture missing-negative 1 0 0 0
fixture contract-failure 1 0 0 1
echo 'PASS: operational summary contracts (8/8)'
