#!/usr/bin/env bash
# Synthetic orchestration controls only. Does not run/qualify host gates.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
repo="$tmp/repo"; fake="$tmp/fake"
mkdir -p "$repo/tests/qualification" "$fake" "$repo/build/keep-user-build"
touch "$repo/build/keep-user-build/not-a-disposable-file"
cp "$root/tests/qualification/"{check_release_audit,qualification_evidence}.sh "$repo/tests/qualification/"
# Fake CMake and validator exist only in this isolated orchestration fixture.
printf '#!/bin/bash\nexit 0\n' > "$fake/ctest"; chmod +x "$fake/ctest"
cat > "$fake/cmake" <<'MOCK'
#!/usr/bin/env bash
set -eu
if [[ ${1:-} == --build && ${2:-} == build/audit-native ]]; then
  mkdir -p build/audit-native
  cat > build/audit-native/workers_evidence <<'VALIDATOR'
#!/usr/bin/env bash
set -eu
[[ $# == 2 && $1 == --operational && -f $2/summary.txt ]] || exit 2
[[ ${U19_BAD_OPERATIONAL:-0} != 1 ]] || { echo WRONG; exit 0; }
[[ ${U19_FAIL_OPERATIONAL:-0} != 1 ]] || exit 1
if [[ ${U19_DUP_OPERATIONAL:-0} == 1 ]]; then echo 'PASS: operational installed gate (13 smoke checks + 16 configuration cases = 29/29)'; fi
echo 'PASS: operational installed gate (13 smoke checks + 16 configuration cases = 29/29)'
VALIDATOR
  chmod +x build/audit-native/workers_evidence
fi
MOCK
chmod +x "$fake/cmake"
cat > "$repo/tests/qualification/check_documentation.sh" <<'MOCK'
#!/usr/bin/env bash
set -eu
mkdir -p build/r06-final-reports
if [[ ${U19_BAD_DOCS:-0} == 1 ]]; then echo WRONG > build/r06-final-reports/latest-summary.txt; exit 0; fi
echo 'PASS: actual Doxygen rendering, diagnostics and installed HTML identity' > build/r06-final-reports/latest-summary.txt
MOCK
cat > "$repo/tests/qualification/check_native_abi.sh" <<'MOCK'
#!/usr/bin/env bash
set -eu
mkdir -p "$3"
echo synthetic-only > "$3/report.txt"
if [[ $# == 5 ]]; then
    [[ $5 == ON ]] || exit 2
    [[ ${U19_MQTT_BLOCKED:-0} != 1 ]] || { echo 'BLOCKED: synthetic MQTT prerequisite'; exit 3; }
    [[ ${U19_BAD_MQTT:-0} != 1 ]] || { echo 'WRONG MQTT verdict'; exit 0; }
    echo 'PASS: epoch-1 candidate four-mode ABI inventory and installed package gate (56/56 consumer tests; MQTT ON)'
else
    [[ $# == 4 ]] || exit 2
fi
MOCK
cat > "$repo/tests/qualification/check_installed_lifecycle.sh" <<'MOCK'
#!/usr/bin/env bash
set -eu
[[ $# == 3 ]] || exit 2
mkdir -p "$2"
echo synthetic-only > "$2/report.txt"
if [[ ${U19_BAD_LIFECYCLE:-0} == 1 ]]; then echo 'WRONG lifecycle verdict'; exit 0; fi
if [[ ${U19_DUP_LIFECYCLE:-0} == 1 ]]; then echo 'PASS: fresh installed lifecycle gate (30/30 CTest contracts; core and combined; MQTT OFF)'; fi
echo 'PASS: fresh installed lifecycle gate (30/30 CTest contracts; core and combined; MQTT OFF)'
MOCK
cat > "$repo/tests/qualification/check_deployment.sh" <<'MOCK'
#!/usr/bin/env bash
set -eu
[[ $# == 2 && $1 == --with-config && -x $2 ]] || exit 2
[[ ${U19_OPERATIONAL_BLOCKED:-0} != 1 ]] || exit 3
run="$PWD/build/deployment-reports/run-synthetic"
mkdir -p "$run"
if [[ ${U19_BAD_OP_PATH:-0} == 1 ]]; then echo 'Run: /invalid/stale'; else echo "Run: $run"; fi > "$run/summary.txt"
echo 'Overall: PASSED' >> "$run/summary.txt"
cp "$run/summary.txt" build/deployment-reports/latest-summary.txt
cat "$run/summary.txt"
MOCK
cat > "$repo/tests/qualification/check_application_examples.sh" <<'MOCK'
#!/usr/bin/env bash
set -eu
mkdir -p build/r06b-examples-reports
printf '%s\n' 'Verified contracts: 32/32' 'Overall: R06B-APPLICATION-EXAMPLES-PASSED (exit: 0; phase: complete)' > build/r06b-examples-reports/latest-summary.txt
MOCK
cat > "$repo/tests/qualification/run_with_delegated_cgroup.sh" <<'MOCK'
#!/usr/bin/env bash
set -eu
exec "$@"
MOCK
cat > "$repo/tests/qualification/check_secure_sandbox.sh" <<'MOCK'
#!/usr/bin/env bash
set -eu
mkdir -p build/secure-sandbox-reports
echo 'Overall: PASSED (exit: 0; phase: complete)' > build/secure-sandbox-reports/latest-summary.txt
MOCK
cat > "$repo/tests/qualification/run_performance_baseline.sh" <<'MOCK'
#!/usr/bin/env bash
set -eu
mkdir -p build/performance-reports
printf '%s\n' 'Overall: PASSED' 'Validated: 51 batches, 48030 samples' 'Report contract: PASS (7 tests)' > build/performance-reports/latest-summary.txt
MOCK
(cd "$repo" && find ./tests/qualification -type f -print0 | sort -z | xargs -0 sha256sum > RELEASE-SHA256.txt)
export PATH="$fake:$PATH" WORKERS_BUILD_JOBS=2
unset LD_PRELOAD LD_LIBRARY_PATH LD_AUDIT GCOV_PREFIX GCOV_PREFIX_STRIP
summary="$repo/build/release-audit-reports/latest-summary.txt"
runner="$repo/tests/qualification/check_release_audit.sh"
check() { local want=$1 rc=0; shift; "$@" > "$tmp/out" 2>&1 || rc=$?; [[ $rc == "$want" ]] || { cat "$tmp/out"; return 1; }; }
check 0 bash "$runner" all
grep -Fxq 'Overall: PASSED (exit: 0)' "$summary"
[[ $(grep -Ec '^[a-z-]+ +PASS \(exit: 0\)$' "$summary") == 8 ]]
check 0 bash "$runner" abi-mqtt
grep -Eq '^abi-mqtt +PASS \(exit: 0\)$' "$summary"
grep -Eq '^abi-api +NOT_RUN ' "$summary"
grep -Eq '^examples +NOT_RUN ' "$summary"
check 1 env U19_BAD_MQTT=1 bash "$runner" abi-mqtt
 grep -Eq '^abi-mqtt +FAIL \(exit: 1\)$' "$summary"
check 1 env U19_MQTT_BLOCKED=1 bash "$runner" abi-mqtt
 grep -Eq '^abi-mqtt +BLOCKED \(exit: 3\)$' "$summary"
check 0 bash "$runner" lifecycle
grep -Eq '^lifecycle +PASS \(exit: 0\)$' "$summary"
grep -Eq '^abi-mqtt +NOT_RUN ' "$summary"
check 1 env U19_BAD_LIFECYCLE=1 bash "$runner" lifecycle
grep -Eq '^lifecycle +FAIL \(exit: 1\)$' "$summary"
check 1 env U19_DUP_LIFECYCLE=1 bash "$runner" lifecycle
grep -Eq '^lifecycle +FAIL \(exit: 1\)$' "$summary"
check 0 bash "$runner" operational
grep -Eq '^operational +PASS \(exit: 0\)$' "$summary"
grep -Eq '^lifecycle +NOT_RUN ' "$summary"
for invalid in U19_BAD_OPERATIONAL U19_FAIL_OPERATIONAL U19_DUP_OPERATIONAL U19_BAD_OP_PATH; do
  check 1 env "$invalid=1" bash "$runner" operational
  grep -Eq '^operational +FAIL \(exit: 1\)$' "$summary"
done
check 1 env U19_OPERATIONAL_BLOCKED=1 bash "$runner" operational
grep -Eq '^operational +BLOCKED \(exit: 3\)$' "$summary"
check 1 env U19_BAD_DOCS=1 bash "$runner" documentation performance
grep -Eq '^documentation +FAIL \(exit: 1\)$' "$summary"
grep -Eq '^performance +PASS \(exit: 0\)$' "$summary"
grep -Eq '^sandbox +NOT_RUN ' "$summary"
grep -Fxq 'Overall: INCOMPLETE (exit: 1)' "$summary"
check 2 bash "$runner" documentation documentation
check 3 env WORKERS_BUILD_JOBS=80 bash "$runner" documentation
grep -Fxq 'Overall: INCOMPLETE (exit: 3)' "$summary"
# Modified source must not qualify, even if a mocked gate would return success.
echo '# changed' >> "$repo/tests/qualification/check_secure_sandbox.sh"
check 1 bash "$runner" sandbox
grep -Fxq 'FAIL: manifest integrity' "$summary"
[[ -e $repo/build/keep-user-build/not-a-disposable-file ]]
[[ $(find "$repo/build" -maxdepth 1 -name '.release-audit-*' | wc -l) == 0 ]]
# The actual deployment runner must emit its fresh failure summary even if
# errexit fires inside a build group whose stdout/stderr are redirected.
redirect="$tmp/deployment-redirect"
mkdir -p "$redirect/tests/qualification" "$redirect/fake"
cp "$root/tests/qualification/check_deployment.sh" "$redirect/tests/qualification/"
# These isolated fake tools fail before any build, TLS or user-manager action.
for tool in systemctl systemd-run systemd-analyze openssl ctest; do
  printf '#!/bin/bash\nexit 0\n' > "$redirect/fake/$tool"; chmod +x "$redirect/fake/$tool"
done
printf '#!/bin/bash\necho synthetic-build-failure\nexit 7\n' > "$redirect/fake/cmake"
chmod +x "$redirect/fake/cmake"
check 7 env PATH="$redirect/fake:$PATH" bash "$redirect/tests/qualification/check_deployment.sh"
redirect_summary="$redirect/build/deployment-reports/latest-summary.txt"
grep -Fxq 'Overall: FAILED (stage: build, exit: 7)' "$redirect_summary"
grep -Fxq synthetic-build-failure "$redirect_summary"
tail -n "$(wc -l < "$redirect_summary")" "$tmp/out" | cmp - "$redirect_summary"
echo 'PASS: U19 audit summary, false-green rejection, independent continuation, preflight, integrity and cleanup (synthetic only)'
