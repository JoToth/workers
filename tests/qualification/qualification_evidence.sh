#!/usr/bin/env bash
# Shared final-stage verdict checks. No stale evidence, no local result as host PASS.
workers_final_exact() { [[ $(grep -Fxc -- "$2" "$1" || true) == 1 ]]; }
workers_final_validate() {
    local gate=$1 file=$2 name
    [[ -s $file ]] || return 1
    case $gate in
        native-tools) workers_final_exact "$file" 'Overall: R06C-NATIVE-TOOLS-PASSED (exit: 0)' && workers_final_exact "$file" 'Validated: 51 batches, 48030 samples';;
        runtime)
            workers_final_exact "$file" 'Overall: R06C-NATIVE-CORE-QUALIFICATION-PASSED (exit: 0)' || return 1
            [[ $(grep -c '^Gate:' "$file" || true) == 13 ]] || return 1
            for name in integrity release installed-startup installed-callback installed-policy installed-restart installed-cause abi-api coverage asan tsan stress-smoke stress-soak; do
                [[ $(grep -Ec "^Gate: $name +PASS \\(exit: 0\\)$" "$file" || true) == 1 ]] || return 1
            done
            ;;
        sanitizers)
            workers_final_exact "$file" 'Overall: R06C-NATIVE-CORE-SANITIZERS-PASSED (exit: 0)' || return 1
            [[ $(grep -c '^Gate:' "$file" || true) == 3 ]] || return 1
            for name in integrity asan tsan; do
                [[ $(grep -Ec "^Gate: $name +PASS \(exit: 0\)$" "$file" || true) == 1 ]] || return 1
            done
            workers_final_exact "$file" 'PASS: native evidence contracts (20/20)' || return 1
            workers_final_exact "$file" 'PASS: original sanitizer evidence replay contracts (5/5; historical failed LastTest logs remain rejected)' || return 1
            workers_final_exact "$file" 'PASS: U14 phase inventory controls (6/6)' || return 1
            for name in 133 124 16; do
                workers_final_exact "$file" "PASS: exact executed CTest evidence ($name targets, 1 repetitions)" || return 1
            done
            [[ $(grep -Fxc 'PASS: complete LastTest.log, no sanitizer diagnostic' "$file" || true) == 3 ]] || return 1
            ;;
        examples) workers_final_exact "$file" 'Verified contracts: 32/32' && workers_final_exact "$file" 'Overall: R06B-APPLICATION-EXAMPLES-PASSED (exit: 0; phase: complete)';;
        operations)
            workers_final_exact "$file" 'Overall: R06C-NATIVE-OPERATIONS-CONTROLS-PASSED (exit: 0)' || return 1
            for name in 'operational summary contracts (8/8)' 'handoff test environment selection contracts (11/11)' 'inactive stage audit contracts (10/10)' 'external evidence intake contracts (13/13; synthetic only)' 'native application coverage accounting contracts (12/12)' 'actual GCC coverage reporter contracts (3/3)' 'normal secure worker controls (4/4 groups)' 'systemd entry-point controls (3/3 groups; mode=--controls-only)' 'owner CLI refusal controls 12/12' 'owner service startup and refusal controls 10/10' 'external handoff startup controls (10/10 groups)'; do
                workers_final_exact "$file" "PASS: $name" || return 1
            done
            ;;
        normal-systemd) workers_final_exact "$file" 'Overall: NORMAL-SECURE-WORKER-SYSTEMD-CLOSURE-HOST-PASSED (exit: 0; phase: complete)' && workers_final_exact "$file" 'Normal-startup example unique-line union: 100/100 (100.00%; uncovered: 0)';;
        secure-sandbox) workers_final_exact "$file" 'Overall: APPLICATION-COVERAGE-CLOSURE-PASSED (exit: 0; phase: complete)' && workers_final_exact "$file" 'Closure application unique-line union: 342/342 (100.00%; uncovered: 0)' && workers_final_exact "$file" 'PASS: application 100% unique-line coverage (integration and reference evidence separate)';;
        handoff-reference) workers_final_exact "$file" 'Overall: HANDOFF-REFUSAL-COVERAGE-PASSED (exit: 0; negative reference only)';;
        performance) workers_final_exact "$file" 'Overall: PASSED' && workers_final_exact "$file" 'Validated: 51 batches, 48030 samples' && workers_final_exact "$file" 'Report contract: PASS (7 tests)';;
        documentation) workers_final_exact "$file" 'PASS: actual Doxygen rendering, diagnostics and installed HTML identity';;
        docs-static) workers_final_exact "$file" "PASS: exact public source header inventory (44/44)" && [[ $(grep -Ec "^PASS: [0-9]+ current Markdown pages, [0-9]+ local paths$" "$file" || true) == 1 ]];;
        *) return 1;;
    esac
}
workers_final_verdict() {
    local state blocked=0
    for state in "$@"; do
        case $state in PASS) ;; BLOCKED|NOT_RUN) blocked=1;; *) return 1;; esac
    done
    if (( blocked )); then return 3; fi
    return 0
}
# Only qualified evidence files are copied; no build objects or third-party source trees.
workers_final_archive() (
    set -euo pipefail
    local source=$1 output=$2
    cd "$source"
    find build coverage-report \( -type d \( -name CMakeFiles -o -name _deps -o -name .git \) -prune \) -o \
        -type f \( -name '*.log' -o -name '*.txt' -o -name '*.tsv' -o -name '*.xml' -o -name '*.sha256' -o -name '*.gcov.json.gz' -o -name '*.tar.gz' -o -name '*.md' \) -print0 2>/dev/null | \
        tar --null -T - -czf "$output"
)
