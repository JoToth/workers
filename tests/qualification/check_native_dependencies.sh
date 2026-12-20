#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
cd "$root"
[[ $# == 0 ]] || exit 2
fail(){ printf 'FAIL: %s\n' "$*" >&2; exit 9; }
self=./tests/qualification/check_native_dependencies.sh
active=0
while IFS= read -r -d '' file; do
    [[ $file != *.py ]] || fail "interpreter source: $file"
    [[ $file != *.sh ]] || bash -n "$file" || fail "invalid shell syntax: $file"
    active=$((active+1))
    [[ $file != "$self" ]] || continue
    if grep -inE '(^|[^[:alnum:]_])python([0-9.]*)?([^[:alnum:]_]|$)|Python[23]?_(EXECUTABLE|Interpreter)|\.py([^[:alnum:]_]|$)' "$file"; then fail "interpreter dependency or reference: $file"; fi
done < <(find . \( -path './.git' -o -path './build' -o -path './coverage-report' \) -prune -o -type f \( -name '*.sh' -o -name '*.py' -o -name CMakeLists.txt -o -name CMakePresets.json -o -name Doxyfile -o -name '*.service.in' -o -name '*.slice.in' -o -name '*.cmake' -o -name '*.cmake.in' -o -name '*.yml' -o -name '*.yaml' \) -print0)
[[ ! -e CURRENT-STATUS.md ]] || fail 'development materials in public tree'
# Catch stale source-relative includes after repository moves, before an
# expensive installed example/qualification build. Explicit ./ and ../ paths
# must resolve from the including file, not depend on accidental -I paths.
relative_includes=0
while IFS= read -r -d '' file; do
    while IFS= read -r relative; do
        relative_includes=$((relative_includes+1))
        [[ -f "${file%/*}/$relative" ]] || fail "unresolved relative include: $file -> $relative"
    done < <(sed -nE 's|^[[:space:]]*#[[:space:]]*include[[:space:]]*"(\.\.?/[^"]+)".*$|\1|p' "$file")
done < <(find . \( -path './.git' -o -path './build' -o -path './coverage-report' \) -prune -o -type f \( -name '*.c' -o -name '*.cc' -o -name '*.cpp' -o -name '*.cxx' -o -name '*.h' -o -name '*.hpp' -o -name '*.hxx' -o -name '*.ipp' \) -print0)
printf 'PASS: %d explicit source-relative includes resolve\n' "$relative_includes"
# Preserve the original contributor documentation directory, but reject
# historical iteration records and any other unreviewed content beneath it.
if [[ -e docs/internal || -L docs/internal ]]; then
    [[ -d docs/internal && ! -L docs/internal ]] || fail 'invalid internal documentation directory'
    while IFS= read -r -d '' file; do
        case "$file" in
            docs/internal/overview.md|docs/internal/queue_internals.md|docs/internal/thread_pool_internals.md|docs/internal/multinode_internals.md)
                [[ -f $file && ! -L $file ]] || fail "invalid internal documentation file: $file" ;;
            *) fail "development materials in public tree: $file" ;;
        esac
    done < <(find docs/internal -mindepth 1 -print0)
fi
printf 'PASS: static native dependency audit (%d current build/shell/config files; zero archived interpreter sources or runners)\n' "$active"
printf 'Scope: static source inventory only; dynamic host qualification is separate.\n'
