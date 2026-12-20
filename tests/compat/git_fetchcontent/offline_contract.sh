#!/usr/bin/env bash
# Test only the local-Git orchestration and dependency handoff. The CMake and
# CTest stand-ins are inert assertions; a real package build is a separate test.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../../.." && pwd -P)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
pkg="$tmp/installed SyError/lib/cmake/SyError"
mkdir -p "$pkg" "$tmp/bin" "$tmp/work"
# Marker only: the stand-ins never load or compile this file.
touch "$pkg/SyErrorConfig.cmake"
export OFFLINE_TEST_PACKAGE="$(realpath -e -- "$pkg")" OFFLINE_TEST_LOG="$tmp/calls"
cat > "$tmp/bin/cmake" <<'MOCK'
#!/usr/bin/env bash
set -euo pipefail
[[ $GIT_ALLOW_PROTOCOL == file && $GIT_CONFIG_NOSYSTEM == 1 && $GIT_CONFIG_GLOBAL == /dev/null ]]
if [[ $1 == -S ]]; then
    repo=; package=; dir=; cppdeps=; argtree=
    for item in "$@"; do case $item in
        -DWORKERS_REPOSITORY=*) repo=${item#*=};;
        -DWORKERS_SYERROR_DIR=*) package=${item#*=};;
        -DSyError_DIR=*) dir=${item#*=};;
        -DWORKERS_FETCH_CPPDEPS=*) cppdeps=${item#*=};;
        -DWORKERS_FETCH_ARGTREE=*) argtree=${item#*=};;
    esac; done
    [[ $package == "$OFFLINE_TEST_PACKAGE" && $dir == "$package" && $cppdeps == OFF && $argtree == OFF ]]
    [[ -f $repo/deps.cmake && -f $repo/CMakeLists.txt && ! -e $repo/maintainer && ! -e $repo/build ]]
    [[ $(git -C "$repo" branch --show-current) == main ]]
    [[ -z $(git -C "$repo" tag) ]]
    echo configure >> "$OFFLINE_TEST_LOG"
elif [[ $1 == --build ]]; then
    echo build >> "$OFFLINE_TEST_LOG"
else exit 2
fi
MOCK
cat > "$tmp/bin/ctest" <<'MOCK'
#!/usr/bin/env bash
set -euo pipefail
[[ $GIT_ALLOW_PROTOCOL == file ]]
echo ctest >> "$OFFLINE_TEST_LOG"
MOCK
chmod +x "$tmp/bin/"*
export PATH="$tmp/bin:$PATH"
bash "$root/tests/compat/git_fetchcontent/check.sh" "$root" "$tmp/work" 2 "$pkg"
[[ $(cat "$OFFLINE_TEST_LOG") == $'configure\nbuild\nctest' ]]
rm -- "$pkg/SyErrorConfig.cmake"
if bash "$root/tests/compat/git_fetchcontent/check.sh" "$root" "$tmp/work" 2 "$pkg"; then exit 1; fi
[[ $(wc -l < "$OFFLINE_TEST_LOG") == 3 ]]
echo 'PASS: offline Git commit, exact dependency path handoff, fetch disabled and missing package rejection (orchestration only)'
