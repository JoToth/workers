#!/usr/bin/env bash
set -euo pipefail
if [[ -n ${WORKERS_QUALIFICATION_THREADED_RUNNER:-} ]]; then
  target=$WORKERS_QUALIFICATION_THREADED_RUNNER
  base=${WORKERS_TEST_DELEGATED_CGROUP_ROOT:?}
  [[ $target == "$base/thread-domain/runner" && $(<"$target/cgroup.type") == threaded ]] || exit 2
  # Move this test process only; descendants inherit its resource domain.
  printf '%s\n' "$$" > "$target/cgroup.procs"
fi
exec "$@"
