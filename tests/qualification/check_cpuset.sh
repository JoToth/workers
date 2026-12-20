#!/usr/bin/env bash
# Caller supplies pre-delegated writable cgroup v2 parents. No sudo or system
# configuration changes are attempted by this script.
set -euo pipefail
build=${1:?usage: check_cpuset.sh BUILD_DIR [LOG_FILE]}
log=${2:-u07-cpuset-qualification.log}
: "${WORKERS_TEST_CPUSET_PARENT:?set writable domain parent with cpuset enabled}"
: "${WORKERS_TEST_THREADED_CPUSET_PARENT:?set writable threaded parent with cpuset enabled}"
for path in "$WORKERS_TEST_CPUSET_PARENT" "$WORKERS_TEST_THREADED_CPUSET_PARENT"; do
    [[ -d "$path" && -w "$path" && -r "$path/cpuset.cpus.effective" ]] || { echo "UNQUALIFIED: $path is not writable/readable"; exit 1; }
done
set +e
ctest --test-dir "$build" -R '^workers_cpuset_(domain|domain_body|threaded)_kernel$' --output-on-failure --no-tests=error 2>&1 | tee "$log"
rc=${PIPESTATUS[0]}
set -e
if [[ $rc -ne 0 ]] || grep -Eq 'Skipped|Not Run|\*\*\*Failed' "$log" || ! grep -Eq '100% tests passed, 0 tests failed out of 3' "$log"; then
    echo 'U07 CPUSET QUALIFICATION FAILED / UNQUALIFIED' | tee -a "$log"
    exit 1
fi
echo 'U07 CPUSET QUALIFICATION PASSED (3/3 real delegated kernel tests)' | tee -a "$log"
