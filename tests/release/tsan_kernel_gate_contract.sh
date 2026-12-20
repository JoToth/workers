#!/usr/bin/env bash
# Inert command-level regression: the kernel phase is mandatory and the
# runtime phase keeps TSan and all non-namespace cgroup contracts enabled.
set -euo pipefail
(( $# == 1 )) || { echo 'Usage: tsan_kernel_gate_contract.sh PATH_TO_TSAN_SH' >&2; exit 2; }
tmp="$(mktemp -d)"
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/project/tests/qualification" "$tmp/bin"
cp "$1" "$tmp/project/tests/qualification/tsan.sh"
cp "$(dirname -- "$1")/run_qualification_ctest.sh" "$(dirname -- "$1")/check_release_execution_evidence.sh" "$tmp/project/tests/qualification/"
cp "$(dirname -- "$1")/qualification_path.sh" "$tmp/project/tests/qualification/"
# This command-routing mock has no real kernel or broker. Stub only its
# private preflight, never the production helper or real qualification.
cat > "$tmp/project/tests/qualification/qualification_fixture_checks.sh" <<'MOCK'
workers_require_qualification_fixtures() { :; }
MOCK
export WORKERS_TEST_DELEGATED_CGROUP_ROOT="$tmp/mock-delegation"
chmod +x "$tmp/project/tests/qualification/"*.sh
export TSan_CONTRACT_LOG="$tmp/commands"
cat > "$tmp/bin/cmake" <<'MOCK'
#!/usr/bin/env bash
set -eu
printf 'cmake' >> "$TSan_CONTRACT_LOG"
printf ' <%s>' "$@" >> "$TSan_CONTRACT_LOG"
printf '\n' >> "$TSan_CONTRACT_LOG"
MOCK
cat > "$tmp/bin/ctest" <<'MOCK'
#!/usr/bin/env bash
set -eu
printf 'ctest' >> "$TSan_CONTRACT_LOG"
printf ' <%s>' "$@" >> "$TSan_CONTRACT_LOG"
printf '\n' >> "$TSan_CONTRACT_LOG"
if [[ " $* " == *'/tsan-kernel-gate '* ]]; then
  names=(workers_namespace_seccomp_enforcement_contract_tests workers_private_root_mount_contract_tests workers_isolation_ipc_private workers_isolation_ipc_private-cgroup workers_process_body workers_process_group_body workers_process_group_body_failure workers_body_cgroup_rejection workers_body_cgroup_kernel workers_cgroup_managed_kernel workers_cgroup_managed_failure_kernel workers_execution_process_body_affinity workers_cpuset_domain_body_kernel workers_execution_host_startup_failure workers_public_api_failure workers_cgroup_v2_enforcement_contract_tests)
  rc=${TSan_CONTRACT_KERNEL_RC:-0}
  skip=${TSan_CONTRACT_KERNEL_SKIP:-0}
  skip_name=workers_process_body
  missing=${TSan_CONTRACT_KERNEL_MISSING:-0}
else
  [[ "${TSAN_OPTIONS:-}" == 'halt_on_error=1:history_size=7' ]] || exit 92
  names=(workers_isolation_ipc_negative workers_isolation_ipc_basic workers_isolation_ipc_concurrent workers_isolation_ipc_timeout workers_cgroup_v2_enforcement_contract_tests workers_process_body_guard workers_execution_native_affinity workers_executable_affinity workers_cpuset_domain_kernel workers_cpuset_threaded_kernel workers_cgroup_threaded_kernel workers_mqtt_options workers_managed_mqtt_plain workers_managed_mqtt_tls workers_managed_mqtt_bad-host workers_managed_mqtt_bad-auth workers_managed_mqtt_cgroup)
  rc=${TSan_CONTRACT_RUNTIME_RC:-0}
  skip=${TSan_CONTRACT_SKIP:-0}
  skip_name=workers_managed_mqtt_tls
  missing=${TSan_CONTRACT_RUNTIME_MISSING:-0}
  if [[ ${TSan_CONTRACT_WRONG_PHASE:-0} == 1 ]]; then names+=(workers_process_body); fi
fi
if [[ $missing == 1 ]]; then unset 'names[1]'; fi
i=0
for name in "${names[@]}"; do
  ((++i)); result=Passed
  if [[ $skip == 1 && $name == "$skip_name" ]]; then result='***Skipped'; fi
  printf '%s/%s Test #%s: %s .... %s 0.01 sec\n' "$i" "${#names[@]}" "$i" "$name" "$result"
done
echo "100% tests passed, 0 tests failed out of ${#names[@]}"
exit "$rc"
MOCK
chmod +x "$tmp/bin/cmake" "$tmp/bin/ctest"
export PATH="$tmp/bin:$PATH"
unset TSAN_OPTIONS TSan_CONTRACT_KERNEL_RC TSan_CONTRACT_RUNTIME_RC TSan_CONTRACT_SKIP WORKERS_TSAN_OPENSSL_ROOT
fail() { echo "FAIL: $*" >&2; cat "$tmp/commands" "$tmp/output" >&2; exit 1; }
run() {
  : > "$tmp/commands"
  local rc=0
  TSan_CONTRACT_KERNEL_RC="$1" TSan_CONTRACT_RUNTIME_RC="$2" \
    "$tmp/project/tests/qualification/tsan.sh" --clean > "$tmp/output" 2>&1 || rc=$?
  printf '%s' "$rc"
}
[[ "$(run 0 0)" == 0 ]] || fail 'successful mock phases must pass'
mapfile -t commands < "$tmp/commands"
[[ "${#commands[@]}" == 6 ]] || fail 'expected two configures, two builds and two CTest phases'
[[ "${commands[0]}" == *'<-DWORKERS_ENABLE_MQTT=ON>'* &&
   "${commands[0]}" == *'<-DWORKERS_BUILD_EXECUTION_TESTS=ON>'* &&
   "${commands[0]}" == *'<-DWORKERS_TSAN_SPLIT_COMBINED_KERNEL_TEST=ON>'* &&
   "${commands[0]}" == *'<-DWORKERS_TSAN_ISOLATE_MESSAGING_CASES=ON>'* &&
   "${commands[0]}" == *'<-DCMAKE_CXX_FLAGS=-O1 -g -fno-omit-frame-pointer -fsanitize=thread>'* &&
   "${commands[0]}" == *'<-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread>'* &&
   "${commands[0]}" == *'<-DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=thread>'* ]] || fail 'runtime must retain instrumentation and explicitly split combined case'
[[ "${commands[2]}" == *'<-DWORKERS_TSAN_SPLIT_COMBINED_KERNEL_TEST=OFF>'* &&
   "${commands[2]}" == *'<-DWORKERS_TSAN_ISOLATE_MESSAGING_CASES=OFF>'* &&
   "${commands[2]}" == *'<-DCMAKE_CXX_FLAGS=>'* &&
   "${commands[2]}" == *'<-DCMAKE_EXE_LINKER_FLAGS=>'* &&
   "${commands[2]}" == *'<-DCMAKE_SHARED_LINKER_FLAGS=>'* ]] || fail 'kernel build must include complete cgroup suite without sanitizer flags'
[[ "${commands[3]}" == *'<workers_namespace_seccomp_enforcement_contract_tests> <workers_private_root_mount_contract_tests> <workers_cgroup_v2_enforcement_contract_tests>'* ]] || fail 'missing mandatory kernel target'
kernel_regex='^(workers_namespace_seccomp_enforcement_contract_tests|workers_private_root_mount_contract_tests|workers_isolation_ipc_private|workers_isolation_ipc_private-cgroup|workers_process_body|workers_process_group_body|workers_process_group_body_failure|workers_body_cgroup_rejection|workers_body_cgroup_kernel|workers_cgroup_managed_kernel|workers_cgroup_managed_failure_kernel|workers_execution_process_body_affinity|workers_cpuset_domain_body_kernel|workers_execution_host_startup_failure|workers_public_api_failure|workers_cgroup_v2_enforcement_contract_tests)$'
runtime_exclusion='^(workers_namespace_seccomp_enforcement_contract_tests|workers_private_root_mount_contract_tests|workers_isolation_ipc_private|workers_isolation_ipc_private-cgroup|workers_process_body|workers_process_group_body|workers_process_group_body_failure|workers_body_cgroup_rejection|workers_body_cgroup_kernel|workers_cgroup_managed_kernel|workers_cgroup_managed_failure_kernel|workers_execution_process_body_affinity|workers_cpuset_domain_body_kernel|workers_execution_host_startup_failure|workers_public_api_failure)$'
[[ "${commands[4]}" == *'<--no-tests=error>'* && "${commands[4]}" == *'<--stop-on-failure>'* &&
   "${commands[4]}" == *"<-R> <$kernel_regex>"* ]] || fail 'all mandatory unsanitized groups must pass first'
[[ "${commands[5]}" == *'<--no-tests=error>'* && "${commands[5]}" == *'<--stop-on-failure>'* &&
   "${commands[5]}" == *"<-E> <$runtime_exclusion>"* ]] || fail 'runtime must retain the cgroup group and other instrumented groups'
[[ "$(run 8 0)" == 8 ]] || fail 'kernel failure must propagate'
[[ "$(grep -c '^ctest' "$tmp/commands")" == 1 ]] || fail 'runtime ran after failed kernel gate'
[[ "$(run 0 66)" == 66 ]] || fail 'TSan runtime failure must propagate'
[[ "$(grep -c '^ctest' "$tmp/commands")" == 2 ]] || fail 'runtime phase did not run after kernel success'
[[ "$(TSan_CONTRACT_SKIP=1 run 0 0)" == 1 ]] || fail 'skipped MQTT test must fail TSan gate despite CTest exit zero'
[[ "$(TSan_CONTRACT_KERNEL_SKIP=1 run 0 0)" == 1 ]] || fail 'skipped process body must fail'
[[ "$(grep -c '^ctest' "$tmp/commands")" == 1 ]] || fail 'runtime ran after skipped kernel test'
[[ "$(TSan_CONTRACT_KERNEL_MISSING=1 run 0 0)" == 1 ]] || fail 'missing kernel test must fail'
[[ "$(TSan_CONTRACT_RUNTIME_MISSING=1 run 0 0)" == 1 ]] || fail 'missing guard test must fail'
[[ "$(TSan_CONTRACT_WRONG_PHASE=1 run 0 0)" == 1 ]] || fail 'body test accepted in wrong phase'
echo 'PASS: mandatory combined kernel/body gate, retained TSan selection and fail-closed two-phase runner (8 mock cases)'

# Explicit OpenSSL selection is a separate command-level contract. The fake
# files below are not evidence of real dependency instrumentation.
prefix="$tmp/openssl"
mkdir -p "$prefix/include/openssl" "$prefix/lib"
touch "$prefix/include/openssl/ssl.h" "$prefix/lib/libssl.so" "$prefix/lib/libcrypto.so"
cat > "$tmp/bin/nm" <<'MOCK'
#!/usr/bin/env bash
if [[ ${TSan_CONTRACT_NO_INSTRUMENTATION:-0} == 1 ]]; then exit 0; fi
printf ' U __tsan_init\n U __tsan_read8\n U __tsan_write8\n'
MOCK
cat > "$tmp/bin/ldd" <<'MOCK'
#!/usr/bin/env bash
printf 'libssl.so.3 => %s/lib/libssl.so (0x0)\n' "$WORKERS_TSAN_OPENSSL_ROOT"
if [[ ${TSan_CONTRACT_WRONG_OPENSSL:-0} == 1 ]]; then
  printf 'libcrypto.so.3 => /wrong/libcrypto.so (0x0)\n'
else
  printf 'libcrypto.so.3 => %s/lib/libcrypto.so (0x0)\n' "$WORKERS_TSAN_OPENSSL_ROOT"
fi
MOCK
chmod +x "$tmp/bin/nm" "$tmp/bin/ldd"
[[ "$(WORKERS_TSAN_OPENSSL_ROOT="$prefix" run 0 0)" == 0 ]] || fail 'explicit instrumented OpenSSL selection failed'
mapfile -t commands < "$tmp/commands"
[[ "${commands[0]}" == *"<-DOPENSSL_SSL_LIBRARY=$prefix/lib/libssl.so>"* &&
   "${commands[0]}" == *"<-DOPENSSL_CRYPTO_LIBRARY=$prefix/lib/libcrypto.so>"* &&
   "${commands[2]}" != *'-DOPENSSL_SSL_LIBRARY='* ]] || fail 'OpenSSL selection must be explicit and runtime-only'
[[ "$(WORKERS_TSAN_OPENSSL_ROOT="$prefix" TSan_CONTRACT_NO_INSTRUMENTATION=1 run 0 0)" == 2 ]] || fail 'uninstrumented dependency accepted'
[[ ! -s $tmp/commands ]] || fail 'configured after invalid dependency'
[[ "$(WORKERS_TSAN_OPENSSL_ROOT="$prefix" TSan_CONTRACT_WRONG_OPENSSL=1 run 0 0)" == 2 ]] || fail 'wrong loader resolution accepted'
[[ $(grep -c '^ctest' "$tmp/commands" || true) == 0 ]] || fail 'tested after wrong dependency resolution'
rm "$prefix/lib/libcrypto.so"
[[ "$(WORKERS_TSAN_OPENSSL_ROOT="$prefix" run 0 0)" == 2 ]] || fail 'missing dependency accepted'
[[ ! -s $tmp/commands ]] || fail 'configured after missing dependency'
echo 'PASS: explicit OpenSSL prefix selection and rejection (4 mock cases)'
