# Independent processes prevent unrelated mutex lifetime graphs from merging.
set(cases process-binary-control process-environment process-executable process-argument process-directory
  tls-valid-control tls-anchor tls-certificate tls-key tls-crl
  isolation-fault-control isolation-policy-validate isolation-policy-register isolation-private-root isolation-executable isolation-argument)
set(passed 0)
set(failed 0)
foreach(case IN LISTS cases)
  execute_process(COMMAND "${PROBE}" "${case}" "${ECHO}" "${FIXTURES}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 8)
  string(STRIP "${out}" out)
  string(STRIP "${err}" err)
  if(rc STREQUAL "0" AND out STREQUAL "PASS ${case}" AND err STREQUAL "")
    message("${out}")
    math(EXPR passed "${passed}+1")
  else()
    message("FAIL ${case} (exit: ${rc}): ${out} ${err}")
    math(EXPR failed "${failed}+1")
  endif()
endforeach()
message("SUMMARY: ${passed} PASS, ${failed} FAIL (16 required)")
if(NOT passed EQUAL 16 OR NOT failed EQUAL 0)
  message(FATAL_ERROR "Security configuration contract failed")
endif()
