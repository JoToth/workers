#!/usr/bin/env bash
# Executed *inside* a freshly delegated cgroup v2 scope. Move only this
# bootstrap process into its owned runner leaf; never migrate other PIDs.
set -euo pipefail
if (( $# == 0 )); then echo "Usage: $0 COMMAND [ARGS...]" >&2; exit 2; fi
if (( EUID == 0 )); then echo 'Delegated user scope required (no root).' >&2; exit 1; fi
scope_path="$(awk -F: '$1=="0" && $2=="" {print $3}' /proc/self/cgroup)"
if [[ -z "$scope_path" || "$scope_path" == / || "$scope_path" == *'..'* ]]; then
  echo 'Missing cgroup v2 membership' >&2; exit 1
fi
root="/sys/fs/cgroup${scope_path}"
if [[ ! -f "$root/cgroup.controllers" || ! -w "$root/cgroup.procs" ]]; then
  echo 'Not a delegated writable cgroup2 scope' >&2; exit 1
fi
runner="$root/workers-runner-$$"
mkdir -- "$runner"
# Shell builtin: no additional process races with no-internal-process check.
printf '%s\n' "$$" > "$runner/cgroup.procs"
# No host/desktop processes are ever moved. If the manager placed additional
# processes in the scope, controller enabling must fail, not bypass the rule.
if [[ -n "$(<"$root/cgroup.procs")" ]]; then
  echo 'Delegated scope still contains internal processes; refusing unsafe setup' >&2
  exit 1
fi
available=" $(<"$root/cgroup.controllers") "
if [[ "$available" != *' memory '* || "$available" != *' pids '* ]]; then
  echo 'Delegated scope lacks memory and pids controllers' >&2; exit 1
fi
# Enforce the Linux controller state before running any positive kernel tests.
printf '+memory +pids\n' > "$root/cgroup.subtree_control"
enabled=" $(<"$root/cgroup.subtree_control") "
if [[ "$enabled" != *' memory '* || "$enabled" != *' pids '* ]]; then
  echo 'Delegated cgroup controller activation was not confirmed' >&2; exit 1
fi
export WORKERS_TEST_DELEGATED_CGROUP_ROOT="$root"
if [[ ${WORKERS_QUALIFICATION_AUTO_FIXTURES:-0} == 1 ]]; then
  source "$(dirname -- "${BASH_SOURCE[0]}")/qualification_auto_fixtures.sh"
  workers_prepare_fixtures "$root"
fi
exec "$@"
