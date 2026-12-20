#!/usr/bin/env bash
# Synthetic log parser controls only, not broker or kernel evidence.
set -euo pipefail
checker=${1:?checker path required}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
names=(workers_namespace_seccomp_enforcement_contract_tests workers_private_root_mount_contract_tests workers_isolation_ipc_private workers_isolation_ipc_private-cgroup workers_process_body workers_process_group_body workers_process_group_body_failure workers_body_cgroup_rejection workers_body_cgroup_kernel workers_cgroup_managed_kernel workers_cgroup_managed_failure_kernel workers_execution_process_body_affinity workers_cpuset_domain_body_kernel workers_execution_host_startup_failure workers_public_api_failure workers_isolation_ipc_negative workers_isolation_ipc_basic workers_isolation_ipc_concurrent workers_isolation_ipc_timeout workers_cgroup_v2_enforcement_contract_tests workers_process_body_guard workers_execution_native_affinity workers_executable_affinity workers_cpuset_domain_kernel workers_cpuset_threaded_kernel workers_cgroup_threaded_kernel workers_mqtt_options workers_managed_mqtt_plain workers_managed_mqtt_tls workers_managed_mqtt_bad-host workers_managed_mqtt_bad-auth workers_managed_mqtt_cgroup)
i=0
for name in "${names[@]}"; do
  ((++i)); printf '%s/%s Test #%s: %s .... Passed 0.01 sec\n' "$i" "${#names[@]}" "$i" "$name"
done > "$tmp/pass"
echo "100% tests passed, 0 tests failed out of ${#names[@]}" >> "$tmp/pass"
"$checker" "$tmp/pass"
reject() { if "$checker" "$1"; then echo "unexpected PASS: $1" >&2; exit 1; fi; }
sed '/workers_managed_mqtt_tls /d' "$tmp/pass" > "$tmp/missing"; reject "$tmp/missing"
sed '/workers_managed_mqtt_tls /s/Passed/***Skipped/' "$tmp/pass" > "$tmp/skip"; reject "$tmp/skip"
sed '/workers_managed_mqtt_tls /p' "$tmp/pass" > "$tmp/duplicate"; reject "$tmp/duplicate"
sed '/100% tests passed/d' "$tmp/pass" > "$tmp/truncated"; reject "$tmp/truncated"
sed 's/100% tests passed, 0 tests failed/92% tests passed, 1 tests failed/' "$tmp/pass" > "$tmp/fail"; reject "$tmp/fail"
sed 's/out of [0-9][0-9]*/out of 999/' "$tmp/pass" > "$tmp/count"; reject "$tmp/count"
cat "$tmp/pass" > "$tmp/two-summaries"; tail -n 1 "$tmp/pass" >> "$tmp/two-summaries"; reject "$tmp/two-summaries"
echo 'PASS: 8 execution-evidence parser controls (synthetic only)'
