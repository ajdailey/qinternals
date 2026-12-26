# ctest qi_capture: cmake -DQI=<qi.exe> -P QiCheckCapture.cmake. Fails unless qi capture refuses a
# file that is neither .csv nor .qic, a --seconds of 0, an option without its value and what --load
# does not take with exit code 2, the reason and the usage line on stderr and nothing on stdout, and
# unless --load of a file that is not there exits with 1 and says so, without administrator rights.
function(expect_usage reason)
  execute_process(COMMAND "${QI}" capture ${ARGN} RESULT_VARIABLE code OUTPUT_VARIABLE out
                  ERROR_VARIABLE err)
  string(FIND "${err}" "${reason}" at)
  if(NOT code EQUAL 2 OR NOT at EQUAL 0 OR NOT err MATCHES "\nusage: qi " OR NOT out STREQUAL "")
    message(FATAL_ERROR "qi capture ${ARGN} exited ${code}: ${out}${err}")
  endif()
endfunction()

expect_usage("qi: mock.txt does not end in .csv or .qic" -o mock.txt)
expect_usage("qi: with --load, -o needs a file name that ends in .csv, not b.qic" --load a.qic -o b.qic)
expect_usage("qi: --load needs a file name that ends in .qic, not mock.csv" --load mock.csv)
expect_usage("qi: --costly cannot be used with --load" --load a.qic --costly)
expect_usage("qi: --seconds needs a whole number from 1, not 0" --seconds 0)
expect_usage("qi: -o needs a value" -o)

execute_process(COMMAND "${QI}" capture --load qi-no-such-file.qic RESULT_VARIABLE code
                OUTPUT_VARIABLE out ERROR_VARIABLE err)
string(FIND "${err}" "qi: qi-no-such-file.qic could not be read: the file does not exist." at)
if(NOT code EQUAL 1 OR at EQUAL -1 OR NOT out STREQUAL "")
  message(FATAL_ERROR "qi capture --load of a missing file exited ${code}: ${out}${err}")
endif()
