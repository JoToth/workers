#!/usr/bin/env bash
# Offline native coverage tool, with fresh gcov collection only in application-build mode.
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
tool_dir=$(mktemp -d "${TMPDIR:-/tmp}/workers-app-coverage-XXXXXXXX")
trap 'rm -rf -- "$tool_dir"' EXIT
cmake -S "$root/tests/qualification" -B "$tool_dir" -DCMAKE_BUILD_TYPE=Release -DWORKERS_QUALIFICATION_APPLICATION_COVERAGE=ON >"$tool_dir/config.log" 2>&1 || { cat "$tool_dir/config.log" >&2; exit 9; }
cmake --build "$tool_dir" --target workers_application_coverage --parallel "${WORKERS_BUILD_JOBS:-4}" >"$tool_dir/build.log" 2>&1 || { cat "$tool_dir/build.log" >&2; exit 9; }
tool="$tool_dir/workers_application_coverage"
if [[ ${1:-} == application-build ]]; then
    [[ $# == 4 ]] || exit 9
    build=$(realpath -e "$2"); source=$(realpath -e "$3"); output=$(realpath -m "$4")
    mkdir -- "$output"
    for spec in 'secure_sandbox main.cpp' 'secure_sandbox_child child.cpp'; do
        read -r target name <<< "$spec"
        note="$build/CMakeFiles/$target.dir/$name.gcno"; data=${note%.gcno}.gcda
        [[ -f $note && -f $data && -s $data ]] || { echo "Missing application coverage artifacts for $name" >&2; exit 9; }
        dest="$output/$target"; mkdir "$dest"
        (cd "$dest" && timeout 30s gcov --json-format "$note" >gcov.stdout 2>gcov.stderr) || { cat "$dest/gcov.stderr" >&2; exit 9; }
        cat "$dest/gcov.stdout" "$dest/gcov.stderr" > "$dest/gcov.log"
        [[ ! -s $dest/gcov.stderr ]] || { cat "$dest/gcov.stderr" >&2; exit 9; }
    done
    "$tool" application "$source" "$output"
else
    "$tool" "$@"
fi
