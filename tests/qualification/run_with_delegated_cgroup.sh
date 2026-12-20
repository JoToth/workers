#!/usr/bin/env bash
# Optional systemd adapter; Workers production library is systemd-agnostic.
set -euo pipefail
if (( $# == 0 )); then
  echo "Usage: $0 COMMAND [ARGS...]" >&2; exit 2
fi
if ! command -v systemd-run >/dev/null 2>&1; then
  echo 'systemd-run unavailable; provide a pre-delegated cgroup v2 runner.' >&2; exit 1
fi
if (( EUID == 0 )); then
  echo 'Do not run as root; use a delegated user scope.' >&2; exit 1
fi
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec systemd-run --user --scope --collect --same-dir --property=Delegate=yes \
  -- "$here/workers_delegated_scope_bootstrap.sh" "$@"
