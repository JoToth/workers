#!/usr/bin/env bash
# Read-only cgroup v2 delegation diagnostics for Workers preview.8.
# Never writes to cgroupfs, starts child processes in cgroups, or changes permissions.
set -euo pipefail
if (( $# != 0 )); then
  echo "Usage: $0 (read-only, no arguments)" >&2
  exit 2
fi

printf '== Workers cgroup v2 delegation diagnostics (read-only) ==\n'
printf 'uid=%s euid=%s pid=%s\n' "$(id -u)" "$EUID" "$$"

if [[ ! -r /proc/self/cgroup ]]; then
  printf 'BLOCKER: cannot read /proc/self/cgroup\n'
  exit 0
fi
membership="$(awk -F: '$1 == "0" && $2 == "" {print $3; exit}' /proc/self/cgroup)"
printf 'membership=%s\n' "${membership:-<missing>}"
if [[ -z "$membership" || "$membership" != /* || "$membership" == *..* || "$membership" == *\\* ]]; then
  printf 'BLOCKER: unified cgroup v2 membership is absent or invalid\n'
  exit 0
fi

if command -v findmnt >/dev/null 2>&1; then
  printf '\n== Mount for /sys/fs/cgroup ==\n'
  findmnt -T /sys/fs/cgroup -o TARGET,FSTYPE,OPTIONS || true
  filesystem="$(findmnt -n -T /sys/fs/cgroup -o FSTYPE 2>/dev/null || true)"
  mount_opts="$(findmnt -n -T /sys/fs/cgroup -o OPTIONS 2>/dev/null || true)"
else
  printf '\nfindmnt unavailable; mount properties not automatically classified\n'
  filesystem='unknown'
  mount_opts='unknown'
fi

root='/sys/fs/cgroup'
if [[ "$membership" != '/' ]]; then
  root="${root}${membership}"
fi
printf '\n== Paths assumed by current Workers implementation ==\n'
printf 'cgroup_root=%s\n' "$root"
if [[ -n "${WORKERS_TEST_DELEGATED_CGROUP_ROOT:-}" ]]; then
  printf 'explicit_test_delegated_root=%s\n' "$WORKERS_TEST_DELEGATED_CGROUP_ROOT"
fi
if [[ ! -d "$root" ]]; then
  printf 'BLOCKER: membership path does not exist under /sys/fs/cgroup\n'
  printf 'Possible cgroup namespace/mount-root mismatch; manual mountinfo analysis required.\n'
  exit 0
fi

show() {
  local name="$1" path="$root/$1"
  printf '\n-- %s --\n' "$name"
  if [[ -r "$path" ]]; then
    cat -- "$path" || true
  else
    printf '<not readable>\n'
  fi
}
show cgroup.controllers
show cgroup.subtree_control
show cgroup.procs
show cgroup.type

printf '\n== Directory and control-file permissions ==\n'
ls -ld -- "$root" || true
ls -l -- "$root/cgroup.subtree_control" "$root/cgroup.procs" 2>&1 || true
printf 'mkdir permission by mode/ACL approximation: '
if [[ -w "$root" && -x "$root" ]]; then echo yes; else echo no; fi
printf 'subtree_control writable by access check: '
if [[ -w "$root/cgroup.subtree_control" ]]; then echo yes; else echo no; fi

available="$(cat "$root/cgroup.controllers" 2>/dev/null || true)"
enabled="$(cat "$root/cgroup.subtree_control" 2>/dev/null || true)"
has_token() { [[ " $1 " == *" $2 "* ]]; }
printf '\n== Classification ==\n'
if [[ "$filesystem" != 'cgroup2' ]]; then
  echo 'BLOCKER: /sys/fs/cgroup is not verified as cgroup2'
elif [[ ",$mount_opts," == *,ro,* ]]; then
  echo 'BLOCKER: cgroup2 mount is read-only (ro); cannot create or configure child cgroups'
elif ! has_token "$available" memory || ! has_token "$available" pids; then
  echo 'BLOCKER: memory and/or pids controller not listed in cgroup.controllers'
elif ! has_token "$enabled" memory || ! has_token "$enabled" pids; then
  echo 'CONDITIONAL: memory and/or pids are not yet in subtree_control'
  processes="$(cat "$root/cgroup.procs" 2>/dev/null || true)"
  if [[ -n "${processes//[[:space:]]/}" ]]; then
    echo 'BLOCKER: this cgroup has internal processes; enabling domain controllers here is not safe/portable (EBUSY).'
    echo 'Use a separately delegated, already configured scope or cgroup subtree; do not move desktop processes.'
  elif [[ -w "$root/cgroup.subtree_control" ]]; then
    echo 'No internal processes observed; controller activation can be attempted (kernel still decides).'
  else
    echo 'BLOCKER: subtree_control is not writable by this process'
  fi
elif [[ ! -w "$root" || ! -x "$root" ]]; then
  echo 'BLOCKER: current cgroup directory cannot be used to create sub-cgroups'
else
  echo 'NO OBVIOUS PERMISSION BLOCKER; the positive launch may still fail during mkdir, limit write or cgroup.procs assignment.'
  echo 'This read-only report is NOT proof of functioning cgroup enforcement.'
fi
printf '\nNo cgroup files or permissions were modified.\n'
