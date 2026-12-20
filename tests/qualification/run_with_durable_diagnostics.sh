#!/usr/bin/env bash
# Capture console diagnostics in the repository by default.
set -u
umask 077
if (( $# < 2 )) || [[ $1 != -- ]]; then
    echo 'Usage: run_with_durable_diagnostics.sh -- command [argument ...]' >&2
    exit 2
fi
shift
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P) || exit 2
if [[ -n ${WORKERS_DIAGNOSTICS_DIR:-} ]]; then
    # An explicit override is the caller's choice, including an external path.
    reports=$WORKERS_DIAGNOSTICS_DIR
else
    reports=$(realpath -m -- "$root/build/diagnostics") || exit 2
    if [[ "$reports" != "$root/"* ]]; then
        echo 'FAIL: default diagnostic directory escapes repository; command not started' >&2
        exit 2
    fi
fi
if ! mkdir -p -- "$reports"; then
    echo 'FAIL: cannot create diagnostic directory; command not started' >&2
    exit 2
fi
reports=$(cd -- "$reports" && pwd -P) || exit 2
run=$(mktemp -d "$reports/run-XXXXXXXX") || exit 2
log=$run/console.log
status=$run/status.txt
if ! printf 'state=running\n' > "$status" || ! printf 'UTC: %s\n' "$(date -u +%FT%TZ)" > "$log"; then
    echo "FAIL: cannot initialize diagnostics; command not started: $run" >&2
    exit 2
fi
printf 'Diagnostics: %s\n' "$run" >&2
# Preserve the original argument boundaries. No shell evaluation of the command.
"$@" 2>&1 | tee -a -- "$log"
results=("${PIPESTATUS[@]}")
command_rc=${results[0]}
logger_rc=${results[1]}
rc=$command_rc
if (( logger_rc != 0 )); then
    echo "FAIL: console capture failed (exit $logger_rc): $log" >&2
    if (( rc == 0 )); then rc=2; fi
fi
# The running marker remains if execution is interrupted before finalization.
if ! printf 'state=finished\ncommand_exit=%d\nlogger_exit=%d\nwrapper_exit=%d\n' \
    "$command_rc" "$logger_rc" "$rc" > "$run/.status.tmp" ||
    ! mv -f -- "$run/.status.tmp" "$status"; then
    echo "FAIL: cannot finalize diagnostic status: $run" >&2
    if (( rc == 0 )); then rc=2; fi
fi
printf 'Diagnostics: %s (command exit %d, logger exit %d)\n' "$run" "$command_rc" "$logger_rc" >&2
exit "$rc"
