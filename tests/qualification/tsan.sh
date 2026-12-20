#!/usr/bin/env bash
# Independent ThreadSanitizer qualification (never combine with ASan/UBSan).
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$root/tests/qualification/qualification_path.sh"
if [[ -z ${WORKERS_TEST_DELEGATED_CGROUP_ROOT:-} ]]; then
  export WORKERS_QUALIFICATION_AUTO_FIXTURES=1
  exec "$root/tests/qualification/run_with_delegated_cgroup.sh" "$root/tests/qualification/tsan.sh" "$@"
fi
clean=0
if [[ "${1:-}" == "--clean" ]]; then clean=1; shift; fi
if (( $# != 0 )); then echo 'Usage: tests/qualification/tsan.sh [--clean]' >&2; exit 2; fi
for tool in cmake ctest; do command -v "$tool" >/dev/null || { echo "Missing $tool" >&2; exit 2; }; done
source "$root/tests/qualification/qualification_fixture_checks.sh"
workers_require_qualification_fixtures
build="$root/build/tsan"
# The independent unsanitized gate covers namespace enforcement, positive
# fork-without-exec bodies (TSan has a helper thread), and syscall interposition
# fixtures incompatible with sanitizer interposition. Both phases are mandatory.
kernel_build="$root/build/tsan-kernel-gate"
if (( clean )); then rm -rf -- "$build" "$kernel_build"; fi
catch_args=()
if [[ -n ${WORKERS_R03_CATCH2_SOURCE:-} ]]; then catch_args=(-DFETCHCONTENT_SOURCE_DIR_CATCH2="$WORKERS_R03_CATCH2_SOURCE"); fi
debug_args=()
if [[ ${WORKERS_R03_COMPACT_DEBUG:-0} == 1 ]]; then debug_args=(-DCMAKE_CXX_FLAGS_DEBUG=-g1); fi
# An optional independently TSan-instrumented OpenSSL installation can be
# selected for dependency-race diagnosis. Never silently fall back to system
# libraries when an explicit installation was requested.
openssl_args=()
openssl_libs=()
if [[ -n ${WORKERS_TSAN_OPENSSL_ROOT:-} ]]; then
  for tool in realpath nm ldd; do command -v "$tool" >/dev/null || { echo "Missing $tool" >&2; exit 2; }; done
  openssl_root=$(realpath -e -- "$WORKERS_TSAN_OPENSSL_ROOT")
  [[ -f $openssl_root/include/openssl/ssl.h ]] || { echo 'Missing requested OpenSSL headers' >&2; exit 2; }
  for dir in "$openssl_root/lib" "$openssl_root/lib64"; do
    if [[ -f $dir/libssl.so && -f $dir/libcrypto.so ]]; then
      [[ ${#openssl_libs[@]} == 0 ]] || { echo 'Ambiguous requested OpenSSL library directory' >&2; exit 2; }
      openssl_libs=("$(realpath -e -- "$dir/libssl.so")" "$(realpath -e -- "$dir/libcrypto.so")")
    fi
  done
  [[ ${#openssl_libs[@]} == 2 ]] || { echo 'Missing requested OpenSSL shared libraries' >&2; exit 2; }
  for lib in "${openssl_libs[@]}"; do
    [[ $lib == "$openssl_root/"* ]] || { echo "OpenSSL library outside requested prefix: $lib" >&2; exit 2; }
    symbols=$(nm -D --undefined-only "$lib")
    [[ $symbols == *'__tsan_init'* && $symbols == *'__tsan_read'* && $symbols == *'__tsan_write'* ]] || {
      echo "No TSan instrumentation symbols in requested OpenSSL library: $lib" >&2; exit 2;
    }
  done
  openssl_args=(-DOPENSSL_ROOT_DIR="$openssl_root" -DOPENSSL_INCLUDE_DIR="$openssl_root/include"
    -DOPENSSL_USE_STATIC_LIBS=FALSE -DOPENSSL_SSL_LIBRARY="${openssl_libs[0]}" -DOPENSSL_CRYPTO_LIBRARY="${openssl_libs[1]}"
    -DCMAKE_BUILD_RPATH="$(dirname -- "${openssl_libs[0]}");$(dirname -- "${openssl_libs[1]}")")
fi
instrumented_build() {
cmake -S "$root" -B "$build" "${catch_args[@]}" "${debug_args[@]}" "${openssl_args[@]}" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF \
  -DWORKERS_BUILD_TESTS=ON -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON -DWORKERS_ENABLE_MQTT=ON -DWORKERS_BUILD_EXECUTION_TESTS=ON \
  -DWORKERS_BUILD_PROCESS_TESTS=ON -DWORKERS_ENABLE_COVERAGE=OFF \
  -DWORKERS_BUILD_STRESS=ON -DWORKERS_ENABLE_STRESS_TESTS=ON \
  -DWORKERS_TSAN_SPLIT_COMBINED_KERNEL_TEST=ON \
  -DWORKERS_TSAN_ISOLATE_MESSAGING_CASES=ON \
  '-DCMAKE_CXX_FLAGS=-O1 -g -fno-omit-frame-pointer -fsanitize=thread' \
  '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread' \
  '-DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=thread'
cmake --build "$build" --parallel "${WORKERS_BUILD_JOBS:-2}"
if (( ${#openssl_libs[@]} )); then
  # Verify the actual runtime resolution, not merely CMake's cache hints.
  linked=$(ldd "$build/out/tests/workers_tls_timeout_options")
  printf '%s\n' "$linked"
  for i in 0 1; do
    stem=libssl; [[ $i == 0 ]] || stem=libcrypto
    resolved=$(awk -v stem="$stem" '$1 ~ ("^" stem "\\.so") && $2 == "=>" { print $3 }' <<< "$linked")
    [[ -n $resolved && $(realpath -e -- "$resolved") == "${openssl_libs[i]}" ]] || {
      echo "Runtime did not select requested TSan OpenSSL: $stem" >&2; exit 2;
    }
  done
fi
}
if [[ ${WORKERS_R03_COMPACT_TSAN:-0} != 1 ]]; then instrumented_build; fi

# Mandatory, uninstrumented kernel-enforcement gate. The child fixture remains
# a static ELF and real kernel checks retain their strict enforced assertions.
# The same delegated cgroup environment is inherited from the caller.
cmake -S "$root" -B "$kernel_build" "${catch_args[@]}" "${debug_args[@]}" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF \
  -DWORKERS_BUILD_TESTS=ON -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=OFF -DWORKERS_ENABLE_MQTT=OFF -DWORKERS_BUILD_EXECUTION_TESTS=ON \
  -DWORKERS_BUILD_PROCESS_TESTS=ON -DWORKERS_ENABLE_COVERAGE=OFF \
  -DWORKERS_BUILD_STRESS=OFF -DWORKERS_ENABLE_STRESS_TESTS=OFF \
  -DWORKERS_TSAN_SPLIT_COMBINED_KERNEL_TEST=OFF \
  -DWORKERS_TSAN_ISOLATE_MESSAGING_CASES=OFF \
  -DCMAKE_CXX_FLAGS= -DCMAKE_EXE_LINKER_FLAGS= -DCMAKE_SHARED_LINKER_FLAGS=
# The combined cgroup suite also runs under TSan (without its namespace case).
# All other tests in this list are excluded from the instrumented invocation.
unsanitized_only=(workers_namespace_seccomp_enforcement_contract_tests workers_private_root_mount_contract_tests workers_isolation_ipc_private workers_isolation_ipc_private-cgroup
  workers_process_body workers_process_group_body workers_process_group_body_failure
  workers_body_cgroup_rejection workers_body_cgroup_kernel workers_cgroup_managed_kernel
  workers_cgroup_managed_failure_kernel workers_execution_process_body_affinity workers_cpuset_domain_body_kernel
  workers_execution_host_startup_failure workers_public_api_failure)
join_regex() { local IFS='|'; printf '^(%s)$' "$*"; }
kernel_regex=$(join_regex "${unsanitized_only[@]}" workers_cgroup_v2_enforcement_contract_tests)
cmake --build "$kernel_build" --parallel "${WORKERS_BUILD_JOBS:-2}" \
  --target workers_namespace_seccomp_enforcement_contract_tests workers_private_root_mount_contract_tests \
           workers_cgroup_v2_enforcement_contract_tests workers_isolation_ipc_contract workers_process_body workers_process_group_body \
           workers_process_group_body_failure workers_body_cgroup workers_cgroup_managed workers_cgroup_managed_failure \
           workers_execution_native_affinity workers_cpuset workers_execution_host_startup_failure workers_public_api_failure
printf '%s\n' '== Mandatory unsanitized kernel, process-body and interposition contracts =='
"$root/tests/qualification/run_qualification_ctest.sh" "$kernel_build/ctest-tsan-kernel.log" --phase tsan-kernel \
  --no-tests=error --test-dir "$kernel_build" --output-on-failure --stop-on-failure -R "$kernel_regex"
if [[ ${WORKERS_R03_COMPACT_TSAN:-0} == 1 ]]; then
  # Only the integrated runner supplies this directory. Preserve the kernel test evidence first.
  cp "$kernel_build/Testing/Temporary/LastTest.log" "$WORKERS_R03_GATE_LOGS/tsan-kernel-LastTest.log"
  if [[ -z ${WORKERS_R03_CATCH2_SOURCE:-} && -f "$kernel_build/_deps/catch2-src/CMakeLists.txt" ]] &&
     [[ -n $(git -C "$kernel_build/_deps/catch2-src" rev-parse --verify HEAD 2>/dev/null) ]] &&
     [[ $(git -C "$kernel_build/_deps/catch2-src" rev-parse --verify HEAD 2>/dev/null) == $(git -C "$kernel_build/_deps/catch2-src" rev-parse --verify 'refs/tags/v3.7.1^{commit}' 2>/dev/null) ]] &&
     git -C "$kernel_build/_deps/catch2-src" diff --quiet HEAD --; then
    mv "$kernel_build/_deps/catch2-src" "$WORKERS_R03_GATE_CACHE/catch2-src"
    export WORKERS_R03_CATCH2_SOURCE="$WORKERS_R03_GATE_CACHE/catch2-src"
    catch_args=(-DFETCHCONTENT_SOURCE_DIR_CATCH2="$WORKERS_R03_CATCH2_SOURCE")
  fi
  rm -rf -- "$kernel_build"
  instrumented_build
fi
printf '%s\n' '== TSan-instrumented runtime and concurrency contracts =='
export TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=1:history_size=7}"
# TSan runtime may be unsupported on restricted kernels/containers: fail visibly.
# Run the regular instrumented suite, including the stress test targets.
# Only the explicit unsanitized-only list is excluded. Host affinity,
# the fork rejection guard, executable affinity, threaded cpuset and MQTT
# stay instrumented. No unsupported launch or skip is PASS.
env -u WORKERS_R03_COMPACT_TSAN "$root/tests/qualification/run_qualification_ctest.sh" "$build/ctest-tsan.log" --phase tsan-runtime --no-tests=error --test-dir "$build" --output-on-failure --stop-on-failure \
  -E "$(join_regex "${unsanitized_only[@]}")"
