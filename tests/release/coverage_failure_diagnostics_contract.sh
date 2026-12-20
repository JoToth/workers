#!/usr/bin/env bash
set -euo pipefail
reporter="${1:?diagnostic reporter required}"
work="${2:?fixture directory required}"
rm -rf -- "$work"
mkdir -p "$work/Testing/Temporary"
cat > "$work/Testing/Temporary/LastTestsFailed.log" <<'END'
11:workers_release_qualification_contract_tests
END
cat > "$work/Testing/Temporary/LastTest.log" <<'END'
Start testing: Dec 04 21:00 UTC
----------------------------------------------------------
2/25 Testing: workers_process_pool_contract_tests
2/25 Test: workers_process_pool_contract_tests
Output:
----------------------------------------------------------
UNRELATED_PROCESS_POOL_OUTPUT_514
<end of output>
Test time =   0.01 sec
----------------------------------------------------------
Test Passed.
"workers_process_pool_contract_tests" end time: Dec 04 21:00 UTC
"workers_process_pool_contract_tests" time elapsed: 00:00:00
----------------------------------------------------------
11/25 Testing: workers_release_qualification_contract_tests
11/25 Test: workers_release_qualification_contract_tests
Command: "bash release_qualification_contract.sh"
Output:
----------------------------------------------------------
FAIL REL-02 installed headers
COMPILER_FAILURE_713: header not found
<end of output>
Test time =   1.01 sec
----------------------------------------------------------
Test Failed.
"workers_release_qualification_contract_tests" end time: Dec 04 21:00 UTC
"workers_release_qualification_contract_tests" time elapsed: 00:00:01
----------------------------------------------------------
End testing: Dec 04 21:00 UTC
END
output="$(bash "$reporter" "$work")"
if [[ "$output" != *COMPILER_FAILURE_713* ]]; then
  echo 'FAIL diagnostic reporter hid the actual failed-test output' >&2
  exit 1
fi
if [[ "$output" == *UNRELATED_PROCESS_POOL_OUTPUT_514* ]]; then
  echo 'FAIL diagnostic reporter included unrelated test output' >&2
  exit 1
fi
if [[ "$output" != *workers_release_qualification_contract_tests* ]]; then
  echo 'FAIL diagnostic reporter omitted failed test name' >&2
  exit 1
fi
printf '%s\n' 'PASS: failed CTest case and cause are shown without unrelated test output'
