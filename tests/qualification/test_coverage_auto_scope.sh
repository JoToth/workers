#!/usr/bin/env bash
# Script-level contract. No privileged operations, network, or real builds.
# A mock systemd-run proves the coverage entrypoint dispatches correctly.
set -euo pipefail
repo="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/bin"
cat > "$tmp/bin/systemd-run" <<'MOCK'
#!/usr/bin/env bash
printf 'systemd-run invoked: %s\n' "$*" >> "$WORKERS_AUTOSCOPE_TEST_LOG"
# Observe the environment at the actual bootstrap boundary, not the payload.
[[ ${WORKERS_QUALIFICATION_AUTO_FIXTURES:-0} == 1 ]] || exit 74
while [[ $# -gt 0 && $1 != -- ]]; do shift; done
shift
[[ ${1##*/} == workers_delegated_scope_bootstrap.sh ]] || exit 75
printf 'bootstrap sees fixture opt-in before payload\n' >> "$WORKERS_AUTOSCOPE_TEST_LOG"
exit 73
MOCK
cat > "$tmp/bin/cmake" <<'MOCK'
#!/usr/bin/env bash
printf 'cmake invoked unexpectedly\n' >> "$WORKERS_AUTOSCOPE_TEST_LOG"
exit 97
MOCK
chmod +x "$tmp/bin/systemd-run" "$tmp/bin/cmake"

run() {
  : > "$tmp/events"
  local rc=0
  env -u WORKERS_TEST_DELEGATED_CGROUP_ROOT -u WORKERS_COVERAGE_AUTOSCOPE_ENTERED -u WORKERS_QUALIFICATION_AUTO_FIXTURES \
    PATH="$tmp/bin:$PATH" WORKERS_AUTOSCOPE_TEST_LOG="$tmp/events" \
    "$@" > "$tmp/output" 2>&1 || rc=$?
  printf '%s' "$rc"
}

# 1. Naked Linux coverage invocation auto-enters a delegated scope.
rc="$(run "$repo/tests/qualification/coverage.sh")"
if (( EUID == 0 )); then
  # The scope wrapper deliberately rejects running as root.
  if [[ "$rc" != 1 ]] || [[ -s "$tmp/events" ]] ||
      ! grep -q 'Do not run as root' "$tmp/output"; then
    echo "FAIL: coverage.sh did not fail closed as root (rc=$rc)" >&2
    cat "$tmp/events" "$tmp/output" >&2
    exit 1
  fi
elif [[ "$rc" != 73 ]] || ! grep -q '^systemd-run invoked:' "$tmp/events" ||
    grep -q '^cmake invoked' "$tmp/events"; then
  echo "FAIL: coverage.sh did not auto-enter delegated scope (rc=$rc)" >&2
  cat "$tmp/events" "$tmp/output" >&2
  exit 1
fi

# A positional --clean request must survive the automatic re-exec.
rc="$(run "$repo/tests/qualification/coverage.sh" --clean)"
if (( EUID != 0 )); then
  if [[ "$rc" != 73 ]] || ! grep -q -- '--clean' "$tmp/events" ||
      ! grep -q 'WORKERS_COVERAGE_AUTOSCOPE_ENTERED=1' "$tmp/events"; then
    echo "FAIL: auto-scope did not forward --clean or recursion guard (rc=$rc)" >&2
    cat "$tmp/events" "$tmp/output" >&2
    exit 1
  fi
fi

# 2. Invalid explicit delegation MUST NOT be silently replaced or ignored.
rc="$(run env WORKERS_TEST_DELEGATED_CGROUP_ROOT=/not/an/actual/delegated/cgroup "$repo/tests/qualification/coverage.sh")"
if [[ "$rc" == 0 || "$rc" == 73 || "$rc" == 97 ]] || [[ -s "$tmp/events" ]]; then
  echo "FAIL: invalid explicit delegated root was ignored/replaced (rc=$rc)" >&2
  cat "$tmp/events" "$tmp/output" >&2
  exit 1
fi

# 3. A failed prior automatic scope must not cause recursive systemd-run.
rc="$(run env WORKERS_COVERAGE_AUTOSCOPE_ENTERED=1 "$repo/tests/qualification/coverage.sh")"
if [[ "$rc" == 0 || "$rc" == 73 || "$rc" == 97 ]] || [[ -s "$tmp/events" ]]; then
  echo "FAIL: auto-scope recursion was not prevented (rc=$rc)" >&2
  cat "$tmp/events" "$tmp/output" >&2
  exit 1
fi

echo 'PASS: coverage auto-scope / explicit root / recursion contract'

# All qualification entrypoints must opt in before systemd-run starts bootstrap.
if (( EUID != 0 )); then
  for entry in coverage sanitize tsan release_qualification; do
    rc="$(run "$repo/tests/qualification/$entry.sh" --clean)"
    if [[ "$rc" != 73 ]] || ! grep -q '^bootstrap sees fixture opt-in before payload$' "$tmp/events" || ! grep -q -- '--clean' "$tmp/events"; then
      echo "FAIL: $entry bootstrap ordering (rc=$rc)" >&2
      cat "$tmp/events" "$tmp/output" >&2
      exit 1
    fi
  done
  echo 'PASS: all four qualification bootstrap environment boundaries'
fi
