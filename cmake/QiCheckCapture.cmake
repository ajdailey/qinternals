# ctest qi_capture: cmake -DQI=<qi.exe> -P QiCheckCapture.cmake. Fails unless qi capture refuses a
# file that is not .csv, a --seconds of 0 and an option without its value with exit code 2, the
# reason and the usage line on stderr and nothing on stdout.
function(expect_usage reason)
  execute_process(COMMAND "${QI}" capture ${ARGN} RESULT_VARIABLE code OUTPUT_VARIABLE out
                  ERROR_VARIABLE err)
  string(FIND "${err}" "${reason}" at)
  if(NOT code EQUAL 2 OR NOT at EQUAL 0 OR NOT err MATCHES "\nusage: qi " OR NOT out STREQUAL "")
    message(FATAL_ERROR "qi capture ${ARGN} exited ${code}: ${out}${err}")
  endif()
endfunction()

expect_usage("qi: mock.qic does not end in .csv" -o mock.qic)
expect_usage("qi: --seconds needs a whole number from 1, not 0" --seconds 0)
expect_usage("qi: -o needs a value" -o)
