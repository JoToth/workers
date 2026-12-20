#!/usr/bin/env bash
# Inert CTest command fixtures; validate shared runner, never claim real tests.
set -euo pipefail
runner=${1:?runner required}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/bin"
cat > "$tmp/bin/ctest" <<'MOCK'
#!/usr/bin/env bash
set -eu
printf 'call\n' >> "$MOCK_CALLS"
cat "$MOCK_LOG"
exit "$MOCK_RC"
MOCK
chmod +x "$tmp/bin/ctest"
export PATH="$tmp/bin:$PATH" MOCK_CALLS="$tmp/calls"
names=(workers_namespace_seccomp_enforcement_contract_tests workers_private_root_mount_contract_tests workers_isolation_ipc_private workers_isolation_ipc_private-cgroup workers_process_body workers_process_group_body workers_process_group_body_failure workers_body_cgroup_rejection workers_body_cgroup_kernel workers_cgroup_managed_kernel workers_cgroup_managed_failure_kernel workers_execution_process_body_affinity workers_cpuset_domain_body_kernel workers_execution_host_startup_failure workers_public_api_failure workers_isolation_ipc_negative workers_isolation_ipc_basic workers_isolation_ipc_concurrent workers_isolation_ipc_timeout workers_cgroup_v2_enforcement_contract_tests workers_process_body_guard workers_execution_native_affinity workers_executable_affinity workers_cpuset_domain_kernel workers_cpuset_threaded_kernel workers_cgroup_threaded_kernel workers_mqtt_options workers_managed_mqtt_plain workers_managed_mqtt_tls workers_managed_mqtt_bad-host workers_managed_mqtt_bad-auth workers_managed_mqtt_cgroup)
i=0
for name in "${names[@]}"; do
  ((++i)); printf '%s/%s Test #%s: %s .... Passed 0.01 sec\n' "$i" "${#names[@]}" "$i" "$name"
done > "$tmp/pass"
echo "100% tests passed, 0 tests failed out of ${#names[@]}" >> "$tmp/pass"
sed '/workers_managed_mqtt_tls /s/Passed/***Skipped/' "$tmp/pass" > "$tmp/skip"
sed '/workers_managed_mqtt_tls /d' "$tmp/pass" > "$tmp/missing"
run() {
  local fixture=$1 ctest_rc=$2 expected=$3 rc=0
  : > "$MOCK_CALLS"
  MOCK_LOG="$tmp/$fixture" MOCK_RC="$ctest_rc" "$runner" "$tmp/logs/result" --no-tests=error > "$tmp/output" 2>&1 || rc=$?
  [[ $rc == "$expected" ]] || { cat "$tmp/output"; echo "Expected $expected, got $rc"; exit 1; }
  [[ $(wc -l < "$MOCK_CALLS") == 1 ]] || { echo 'CTest ran more than once'; exit 1; }
  cmp "$tmp/$fixture" "$tmp/logs/result"
}
run pass 0 0
run skip 0 1
run missing 0 1
run pass 8 8
printf '%s\n' 'PASS: shared CTest runner preserves failure, rejects skips/missing evidence, retains log, no rerun (4 synthetic cases)'
