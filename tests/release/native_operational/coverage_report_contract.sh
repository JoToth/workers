#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
[[ $# == 1 ]] || exit 2
tool=$(realpath -e "$1")
work=$(mktemp -d "${TMPDIR:-/tmp}/workers-gcov-contract-XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cd "$work"
cat > handoff.cpp <<'CPP'
int main(int argc, char**) {
    if (argc > 1) {
        return 2;
    }
    return 0;
}
CPP
c++ --coverage -O0 handoff.cpp -o handoff
./handoff
gcov --json-format handoff.gcno >gcov.log 2>&1
"$tool" handoff "$work/handoff.cpp" "$work/handoff.gcov.json.gz" > actual.txt
cat >expected.txt <<'EXPECTED'
Handoff executable line coverage: 3/4 (75.00%; uncovered: 1)
Handoff uncovered: handoff.cpp:3
PASS: handoff coverage measured; not a 100% qualification gate
EXPECTED
cmp expected.txt actual.txt
# Missing and truncated artifacts must fail, not produce synthetic PASS.
if "$tool" handoff "$work/handoff.cpp" "$work/missing.gz" >/dev/null 2>&1; then exit 1; fi
head -c 10 handoff.gcov.json.gz > truncated.gz
if "$tool" handoff "$work/handoff.cpp" "$work/truncated.gz" >/dev/null 2>&1; then exit 1; fi
echo 'PASS: actual GCC coverage reporter contracts (3/3)'
