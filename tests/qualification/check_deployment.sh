#!/usr/bin/env bash
# Fresh installed consumer + real delegated user service acceptance. No host configuration changes.
set -euo pipefail
umask 077
export LC_ALL=C
# Prefer plain CMake output; the validator also accepts actual SGR-colored logs.
unset CLICOLOR_FORCE
export NO_COLOR=1 CLICOLOR=0
# Preserve the caller output across redirected build/test groups and EXIT.
exec {report_fd}>&1
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
jobs="${WORKERS_BUILD_JOBS:-2}"
with_config=0
validator=
if [[ ${1:-} == --with-config ]]; then
  [[ $# == 2 && -x $2 ]] || { echo "Missing executable configuration validator" >&2; exit 2; }
  with_config=1; validator=$(realpath "$2"); shift 2
fi
[[ $# == 0 && "$jobs" =~ ^[1-9][0-9]?$ ]] && ((jobs<=64)) || { echo "Usage: $0 [--with-config VALIDATOR] (WORKERS_BUILD_JOBS 1..64)" >&2; exit 2; }
report_root="$root/build/deployment-reports"
mkdir -p "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
stage=preflight
unit=
complete=0
# Exact unit name is generated from our private run. Never stop unrelated units.
unit_list() { systemctl --user list-units --all --full --plain --no-legend --no-pager "$1"; }
collected() {
  local name=$1 output i
  for ((i=0;i<50;++i)); do
    output=$(unit_list "$name") || return 1
    [[ -n $output ]] || return 0
    sleep .1
  done
  return 1
}
finish() {
  local rc=$? tmp
  trap - EXIT INT TERM
  set +e
  if [[ -n $unit ]]; then
    timeout --kill-after=2s 20s systemctl --user stop "$unit" >> "$run/service-cleanup.log" 2>&1
    if ! collected "$unit" >> "$run/service-cleanup.log" 2>&1; then
      echo 'FAIL: transient service collection not confirmed' >> "$summary"; rc=1
    fi
  fi
  # Only ephemeral credentials under this run are removed, never operator files.
  if ! rm -rf -- "$run/credentials" "$run/missing-crl" "$run/unsafe-key"; then rc=1; fi
  if (( rc == 0 && complete != 1 )); then rc=1; fi
  if (( rc == 0 )); then echo 'Overall: PASSED' >> "$summary"
  else
    printf 'Overall: %s (stage: %s, exit: %d)\n' "$([[ $rc == 3 ]] && echo BLOCKED || echo FAILED)" "$stage" "$rc" >> "$summary"
    [[ ! -f "$run/$stage.log" ]] || tail -n 40 "$run/$stage.log" >> "$summary"
  fi
  tmp=$(mktemp "$report_root/.latest-XXXXXXXX") && cp "$summary" "$tmp" && mv -f "$tmp" "$report_root/latest-summary.txt" || rc=1
  cat "$summary" >&"$report_fd" || rc=1
  exec {report_fd}>&-
  exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
printf 'Workers v1.0.0 deployment acceptance\nRun: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
printf 'stage\tcontract\tobserved_exit\n' > "$run/stage-results.tsv"
pass() {
  printf 'PASS %s (log: %s/%s.log)\n' "$1" "$run" "$stage" >> "$summary"
  printf '%s\t%s\t%s\n' "$stage" "$1" "${2:-0}" >> "$run/stage-results.tsv"
}
blocked() { echo "BLOCKED: $*" >> "$summary"; exit 3; }
(( EUID != 0 )) || blocked 'ordinary user required; no sudo'
[[ -z ${LD_LIBRARY_PATH:-}${LD_PRELOAD:-}${LD_AUDIT:-}${GCOV_PREFIX:-}${GCOV_PREFIX_STRIP:-} ]] || blocked 'loader/coverage override present'
for tool in cmake ctest c++ openssl systemd-run systemd-analyze systemctl timeout readelf ldd; do
  command -v "$tool" >/dev/null || blocked "missing $tool"
done
systemctl --user list-units --type=service --no-legend --no-pager >/dev/null 2> "$run/preflight.log" || blocked 'working systemd user manager required'
prefix="$run/install"
credentials="$run/credentials"
exe="$prefix/libexec/workers-deployment"
smoke="$exe/workers_deployment_smoke"
echo_child="$exe/workers_deployment_echo"
probe="$exe/workers_deployment_kernel_probe"
lib="$prefix/lib/libWorkers.so.1.0.0"
archive="$prefix/lib/libworkers_process.a"
verify_linkage() {
  local binary=$1 report=$2; local -a resolved
  ldd "$binary" > "$report"
  mapfile -t resolved < <(sed -nE 's/^[[:space:]]*libWorkers\.so\.1[[:space:]]+=>[[:space:]]+(.*)[[:space:]]+\(0x[0-9a-fA-F]+\)[[:space:]]*$/\1/p' "$report")
  [[ ${#resolved[@]} == 1 && -f ${resolved[0]} && $(realpath "${resolved[0]}") == $(realpath "$lib") ]] && ! grep -Fq 'not found' "$report"
}
verify_imports() {
  local report=$1; local -a imported
  mapfile -t imported < "$report"
  [[ ${#imported[@]} == 2 && -f ${imported[0]} && -f ${imported[1]} &&
     $(realpath "${imported[0]}") == $(realpath "$lib") && $(realpath "${imported[1]}") == $(realpath "$archive") ]]
}
stage=build
printf 'Building and installing Release (log: %s/build.log)\n' "$run"
{
  cmake -S "$root" -B "$run/production" -DCMAKE_BUILD_TYPE=Release \
    -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON -DWORKERS_ENABLE_MQTT=OFF \
    -DWORKERS_ENABLE_MULTINODE=ON -DWORKERS_ENABLE_TCP=ON \
    -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF \
    -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF \
    -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
    -DCMAKE_INSTALL_PREFIX="$prefix"
  cmake --build "$run/production" --parallel "$jobs"
  cmake --install "$run/production"
  cp "$run/production/CMakeCache.txt" "$run/library-cache.txt"
  rm -rf -- "$run/production"
  cmake -S "$root/tests/deployment" -B "$run/consumer" -DCMAKE_BUILD_TYPE=Release \
    -DWorkers_DIR="$prefix/lib/cmake/Workers" -DCMAKE_INSTALL_PREFIX="$prefix" \
    -DWORKERS_SMOKE_CREDENTIAL_DIR="$credentials" \
    -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF
  verify_imports "$run/consumer/installed-artifacts.txt"
  cp "$run/consumer/installed-artifacts.txt" "$run/smoke-imports.txt"
  cmake --build "$run/consumer" --parallel "$jobs"
  cmake --install "$run/consumer"
  cp "$run/consumer/CMakeCache.txt" "$run/smoke-cache.txt"
  rm -rf -- "$run/consumer"
  [[ -f $lib && -f $archive && -x $smoke && -x $echo_child && -x $probe ]]
  verify_linkage "$smoke" "$run/smoke-linkage.txt"
  readelf -d --wide "$lib" > "$run/library-dynamic.txt"
  if grep -Eq 'NEEDED.*(libasan|libubsan|libtsan|libgcov|libmosquitto)' "$run/library-dynamic.txt"; then
    echo 'FAIL: unexpected instrumentation or MQTT dependency'; exit 1
  fi
  sha256sum "$lib" "$archive" "$smoke" "$echo_child" "$probe" > "$run/artifacts.sha256"
  echo 'PASS: fresh installed artifacts and exact shared library resolution'
} > "$run/build.log" 2>&1
pass 'fresh Release installed library and smoke consumer'
if ((with_config)); then
  stage=configuration
  {
    cmake -S "$root/tests/security_config" -B "$run/configuration" -DCMAKE_BUILD_TYPE=Release \
      -DWorkers_DIR="$prefix/lib/cmake/Workers" \
      -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF
    verify_imports "$run/configuration/installed-artifacts.txt"
    cp "$run/configuration/installed-artifacts.txt" "$run/configuration-imports.txt"
    cmake --build "$run/configuration" --parallel "$jobs"
    verify_linkage "$run/configuration/workers_security_config_contract" "$run/configuration-linkage.txt"
    sha256sum "$run/configuration/workers_security_config_contract" "$run/configuration/workers_security_config_echo_child" >> "$run/artifacts.sha256"
    cp "$run/configuration/CMakeCache.txt" "$run/configuration-cache.txt"
    ctest --test-dir "$run/configuration" --no-tests=error --output-on-failure --output-junit "$run/configuration-results.xml" -j 1 |& tee "$run/configuration-ctest.log"
    cp "$run/configuration/Testing/Temporary/LastTest.log" "$run/configuration-LastTest.log"
    "$validator" --operational-config "$run/configuration-ctest.log" "$run/configuration-LastTest.log" |& tee "$run/configuration-validated.log"
    sha256sum --quiet -c "$run/artifacts.sha256"
  } > "$run/configuration.log" 2>&1
  pass 'sixteen installed security configuration cases'
fi
stage=credentials
"$root/tests/deployment/provision_demo_credentials.sh" "$credentials" > "$run/credentials.log" 2>&1
pass 'fresh short-lived demo credentials and CRL'
stage=unit
systemd-analyze verify "$prefix/share/workers/deployment/workers-deployment-smoke.service" > "$run/unit.log" 2>&1
echo 'PASS: unit static verification exited 0' >> "$run/unit.log"
pass 'systemd unit static verification'
stage=transport
timeout --kill-after=5s 20s "$smoke" --transport "$credentials" "$echo_child" "$probe" > "$run/transport.log" 2>&1
grep -Fxq 'TRANSPORT SMOKE PASSED' "$run/transport.log"
pass 'installed mTLS FIFO replay and ProcessWorker lifecycle'
# Require the expected rejection, not just any nonzero (especially not a timeout or crash).
reject() {
  local expected="$1"; shift
  local rc=0
  timeout --kill-after=5s 20s "$@" > "$run/$stage.log" 2>&1 || rc=$?
  if [[ "$rc" != 1 ]] || [[ $(grep -Fxc "DEPLOYMENT FAILED: $expected" "$run/$stage.log" || true) != 1 ]]; then
    printf 'Unexpected rejection result (exit: %d, expected: %s)\n' "$rc" "$expected" >> "$run/$stage.log"
    return 1
  fi
  pass "expected rejection: $stage" "$rc"
}
stage=wrong-peer
reject 'mTLS authentication refused' "$smoke" --wrong-peer "$credentials" "$echo_child" "$probe"
stage=revoked
reject 'mTLS authentication refused' "$smoke" --revoked "$credentials" "$echo_child" "$probe"
stage=missing-crl
cp -a "$credentials" "$run/missing-crl"
rm -- "$run/missing-crl/ca.crl.pem"
reject 'credential missing or not a regular file' "$smoke" --transport "$run/missing-crl" "$echo_child" "$probe"
stage=unsafe-key
cp -a "$credentials" "$run/unsafe-key"
chmod 0644 "$run/unsafe-key/client.key.pem"
reject 'private key owner or permissions unsafe' "$smoke" --transport "$run/unsafe-key" "$echo_child" "$probe"
stage=missing-child
reject 'process startup failed' "$smoke" --transport "$credentials" "$run/nonexistent-child" "$probe"
stage=missing-delegation
reject 'explicit delegated cgroup root required' env -u WORKERS_TEST_DELEGATED_CGROUP_ROOT "$smoke" --full "$credentials" "$echo_child" "$probe"
stage=invalid-delegation
reject 'delegated cgroup root rejected' env WORKERS_TEST_DELEGATED_CGROUP_ROOT="$run" "$smoke" --full "$credentials" "$echo_child" "$probe"
stage=recovery
timeout --kill-after=5s 20s "$smoke" --transport "$credentials" "$echo_child" "$probe" > "$run/recovery.log" 2>&1
grep -Fxq 'TRANSPORT SMOKE PASSED' "$run/recovery.log"
pass 'fresh transport startup after negative cases'
stage=delegated-service
printf 'Running delegated user service (log: %s/delegated-service.log)\n' "$run"
name="workers-deployment-$(basename "$run").service"
existing=$(unit_list "$name")
[[ -z $existing ]] || { echo 'FAIL: generated unit name already active'; exit 1; }
unit=$name
# Manager owns the bounded oneshot and child cgroup, not a detached background service.
systemd-run --user --wait --pipe --collect --service-type=oneshot \
  --unit="$unit" \
  --property=Delegate=yes --property=KillMode=control-group \
  --property=TimeoutStartSec=90s --property=TimeoutStopSec=15s \
  --property=Restart=no --property=UMask=0077 --property=NoNewPrivileges=yes \
  --property=MemoryMax=512M --property=TasksMax=128 \
  -- /usr/bin/env -u LD_LIBRARY_PATH -u LD_PRELOAD -u LD_AUDIT -u GCOV_PREFIX -u GCOV_PREFIX_STRIP \
  -u WORKERS_QUALIFICATION_AUTO_FIXTURES "$exe/bootstrap" "$smoke" --full "$credentials" "$echo_child" "$probe" \
  > "$run/delegated-service.log" 2>&1
grep -Fxq 'PASS mandatory namespace seccomp cgroup policy limits teardown' "$run/delegated-service.log"
grep -Fxq 'FULL DEPLOYMENT SMOKE PASSED' "$run/delegated-service.log"
collected "$unit" || { echo 'FAIL: transient service collection not confirmed' >> "$run/delegated-service.log"; exit 1; }
unit=
echo 'PASS: transient service collected' >> "$run/delegated-service.log"
sha256sum --quiet -c "$run/artifacts.sha256"
echo 'PASS: installed artifacts unchanged' >> "$run/delegated-service.log"
pass 'actual delegated systemd service and kernel enforcement'
complete=1
