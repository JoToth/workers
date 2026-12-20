#!/usr/bin/env bash
# Shared read-only qualification fixture checks. No cgroup writes.
check_cgroups() {
    local rc=0 var path canonical mount_opts controllers required controller
    local -a variables=(WORKERS_TEST_DELEGATED_CGROUP_ROOT WORKERS_TEST_BODY_CGROUP WORKERS_TEST_MANAGED_CGROUP_PARENT WORKERS_TEST_THREADED_CGROUP WORKERS_TEST_CPUSET_PARENT WORKERS_TEST_THREADED_CPUSET_PARENT WORKERS_TEST_MQTT_THREADED_PARENT)
    if [[ -n ${WORKERS_TEST_MANAGED_THREADED_PARENT:-} ]]; then variables+=(WORKERS_TEST_MANAGED_THREADED_PARENT); fi
    mount_opts=$(findmnt -n -o VFS-OPTIONS -T /sys/fs/cgroup) || return 1
    printf 'cgroup mount: %s\n' "$mount_opts"
    [[ $(stat -f -c %T /sys/fs/cgroup) == cgroup2fs && ,$mount_opts, != *,ro,* ]] || { echo 'Writable cgroup v2 mount required'; rc=1; }
    for var in "${variables[@]}"; do
        path=${!var:-}
        if [[ -z $path ]]; then echo "Unset $var"; rc=1; continue; fi
        if ! canonical=$(realpath -e -- "$path") || [[ $canonical != /sys/fs/cgroup/* || ! -d $canonical || ! -w $canonical || ! -r $canonical/cgroup.type || $(stat -f -c %T "$canonical") != cgroup2fs ]]; then
            echo "Not a writable non-root cgroup v2 directory: $var=$path"; rc=1; continue
        fi
        printf '%s=%s (%s)\n' "$var" "$canonical" "$(<"$canonical/cgroup.type")"
        case "$var" in
            WORKERS_TEST_THREADED_CGROUP) [[ -w $canonical/cgroup.threads && $(<"$canonical/cgroup.type") == threaded ]] || { echo 'Expected writable threaded leaf'; rc=1; } ;;
            WORKERS_TEST_BODY_CGROUP) [[ -w $canonical/cgroup.procs && $(<"$canonical/cgroup.type") == domain ]] || { echo 'Expected writable domain leaf'; rc=1; } ;;
            *) [[ -w $canonical/cgroup.subtree_control ]] || { echo 'Expected writable subtree_control'; rc=1; } ;;
        esac
        if [[ $var == WORKERS_TEST_DELEGATED_CGROUP_ROOT ]]; then
            [[ -r $canonical/cgroup.procs && -w $canonical/cgroup.procs && -z $(<"$canonical/cgroup.procs") ]] || { echo 'Expected empty writable delegated domain parent'; rc=1; }
        fi
        required=
        case "$var" in
            WORKERS_TEST_DELEGATED_CGROUP_ROOT) required='memory pids' ;;
            WORKERS_TEST_MANAGED_CGROUP_PARENT) required='memory cpu pids' ;;
            *CPUSET_PARENT|WORKERS_TEST_MQTT_THREADED_PARENT) required='cpuset' ;;
            WORKERS_TEST_MANAGED_THREADED_PARENT) required='cpu' ;;
        esac
        if [[ -n $required ]]; then
            if [[ ! -r $canonical/cgroup.subtree_control ]]; then echo 'Missing subtree_control'; rc=1
            else
                controllers=" $(<"$canonical/cgroup.subtree_control") "
                for controller in $required; do
                    [[ $controllers == *" $controller "* ]] || { echo "$var: controller $controller not enabled"; rc=1; }
                done
            fi
        fi
        case "$var" in
            WORKERS_TEST_THREADED_CPUSET_PARENT|WORKERS_TEST_MQTT_THREADED_PARENT|WORKERS_TEST_MANAGED_THREADED_PARENT)
                [[ $(<"$canonical/cgroup.type") == threaded || $(<"$canonical/cgroup.type") == 'domain threaded' ]] || { echo 'Expected threaded parent'; rc=1; } ;;
            WORKERS_TEST_CPUSET_PARENT|WORKERS_TEST_MANAGED_CGROUP_PARENT|WORKERS_TEST_DELEGATED_CGROUP_ROOT)
                [[ $(<"$canonical/cgroup.type") == domain ]] || { echo 'Expected domain parent'; rc=1; } ;;
        esac
        case "$var" in
            *CPUSET_PARENT|WORKERS_TEST_MQTT_THREADED_PARENT) [[ -r $canonical/cpuset.cpus.effective && -n $(<"$canonical/cpuset.cpus.effective") ]] || { echo 'Missing effective cpuset'; rc=1; } ;;
        esac
    done
    for var in WORKERS_TEST_BODY_MEMORY_BYTES WORKERS_TEST_BODY_CPU_QUOTA_US WORKERS_TEST_THREADED_CPU_QUOTA_US; do
        [[ ${!var:-} =~ ^[1-9][0-9]*$ ]] || { echo "Unset or invalid positive integer: $var"; rc=1; }
    done
    if [[ -n ${WORKERS_TEST_BODY_CGROUP:-} && -r $WORKERS_TEST_BODY_CGROUP/memory.max && -r $WORKERS_TEST_BODY_CGROUP/cpu.max ]]; then
        [[ $(<"$WORKERS_TEST_BODY_CGROUP/memory.max") == "${WORKERS_TEST_BODY_MEMORY_BYTES:-}" && $(<"$WORKERS_TEST_BODY_CGROUP/cpu.max") == "${WORKERS_TEST_BODY_CPU_QUOTA_US:-} 100000" ]] || { echo 'Body leaf limits do not match test configuration'; rc=1; }
    fi
    if [[ -n ${WORKERS_TEST_THREADED_CGROUP:-} && -r $WORKERS_TEST_THREADED_CGROUP/cpu.max ]]; then
        [[ $(<"$WORKERS_TEST_THREADED_CGROUP/cpu.max") == "${WORKERS_TEST_THREADED_CPU_QUOTA_US:-} 100000" ]] || { echo 'Threaded leaf CPU quota does not match test configuration'; rc=1; }
    fi
    return "$rc"
}

workers_require_qualification_fixtures() {
  local rc=0 tool
  for tool in mosquitto mosquitto_passwd openssl; do
    command -v "$tool" >/dev/null || { echo "Missing required executable: $tool" >&2; rc=1; }
  done
  check_cgroups || rc=1
  if (( rc )); then
    echo "UNQUALIFIED: prepare real kernel/broker fixtures; see docs/host_setup.md" >&2
    return 2
  fi
}
