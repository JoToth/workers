#!/usr/bin/env bash
# Sourced only by the owned systemd scope bootstrap after moving into runner.
# Domain and threaded tests must run in distinct resource domains.
workers_prepare_fixtures() {
  local base=$1 cpu allowed
  local available=" $(<"$base/cgroup.controllers") " controller
  for controller in memory pids cpu cpuset; do
    [[ $available == *" $controller "* ]] || { echo "Missing delegated controller: $controller" >&2; return 2; }
  done
  printf '+memory +pids +cpu +cpuset\n' > "$base/cgroup.subtree_control"
  allowed=$(awk '/^Cpus_allowed_list:/ {print $2}' /proc/self/status)
  cpu=${allowed%%,*}; cpu=${cpu%%-*}
  [[ $cpu =~ ^[0-9]+$ && $cpu -lt 1024 ]] || return 2
  mkdir -- "$base/body" "$base/managed" "$base/cpuset" "$base/thread-domain"
  printf '134217728\n' > "$base/body/memory.max"
  printf '50000 100000\n' > "$base/body/cpu.max"
  printf '+memory +cpu +pids\n' > "$base/managed/cgroup.subtree_control"
  printf '%s\n' "$cpu" > "$base/cpuset/cpuset.cpus"
  printf '+cpuset\n' > "$base/cpuset/cgroup.subtree_control"
  local td="$base/thread-domain"
  mkdir -- "$td/runner" "$td/leaf" "$td/cpuset"
  for controller in runner leaf cpuset; do printf 'threaded\n' > "$td/$controller/cgroup.type"; done
  printf '+cpu +cpuset\n' > "$td/cgroup.subtree_control"
  printf '50000 100000\n' > "$td/leaf/cpu.max"
  printf '%s\n' "$cpu" > "$td/cpuset/cpuset.cpus"
  printf '+cpuset\n' > "$td/cpuset/cgroup.subtree_control"
  export WORKERS_TEST_BODY_CGROUP="$base/body" WORKERS_TEST_BODY_MEMORY_BYTES=134217728 WORKERS_TEST_BODY_CPU_QUOTA_US=50000
  export WORKERS_TEST_MANAGED_CGROUP_PARENT="$base/managed" WORKERS_TEST_CPUSET_PARENT="$base/cpuset"
  export WORKERS_TEST_THREADED_CGROUP="$td/leaf" WORKERS_TEST_THREADED_CPU_QUOTA_US=50000
  export WORKERS_TEST_THREADED_CPUSET_PARENT="$td/cpuset" WORKERS_TEST_MQTT_THREADED_PARENT="$td/cpuset"
  export WORKERS_QUALIFICATION_THREADED_RUNNER="$td/runner"
  unset WORKERS_TEST_MANAGED_THREADED_PARENT
}
