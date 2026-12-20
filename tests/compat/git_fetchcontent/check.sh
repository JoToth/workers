#!/usr/bin/env bash
# Real local Git transport; no remote repository, personal Git config or network.
set -euo pipefail
[[ $# == 4 ]] || { echo "Usage: $0 SOURCE WORK JOBS SYERROR_DIR" >&2; exit 2; }
root="$1"
run="$(mktemp -d "$2/git-main-XXXXXXXX")"
jobs="$3"
syerror=$(realpath -e -- "$4")
[[ -f "$syerror/SyErrorConfig.cmake" ]] || { echo "Genuine installed SyError package required" >&2; exit 2; }
repo="$run/repository"
mkdir -p "$repo" "$run/empty-template"
# Copy the library's build inputs only; never copy a user's .git, credentials,
# untracked build artifacts or unrelated workspace files.
for item in CMakeLists.txt VERSION LICENSE Doxyfile deps.cmake cmake include src docs; do
  cp -a -- "$root/$item" "$repo/"
done
mkdir -p "$repo/tools"
cp -a -- "$root/tools/docs_check.cpp" "$repo/tools/"
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null GIT_ALLOW_PROTOCOL=file
# No dependency fetching: optional CLI, examples, tests and benchmarks default OFF.
git -C "$repo" init --quiet --initial-branch=main --template="$run/empty-template"
git -C "$repo" add --force --all
git -C "$repo" -c user.name='Workers contract' -c user.email='contract@example.invalid' \
  -c commit.gpgsign=false commit --quiet -m 'Local candidate source snapshot'
cmake -S "$root/tests/compat/git_fetchcontent" -B "$run/consumer" \
  -DCMAKE_BUILD_TYPE=Release -DWORKERS_REPOSITORY="$repo" \
  -DWORKERS_SYERROR_DIR="$syerror" -DSyError_DIR="$syerror" \
  -DWORKERS_FETCH_CPPDEPS=OFF -DWORKERS_FETCH_ARGTREE=OFF
cmake --build "$run/consumer" --parallel "$jobs"
ctest --test-dir "$run/consumer" --no-tests=error --output-on-failure
