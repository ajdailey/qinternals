# ctest qi_handles: cmake -DQI=<qi.exe> -P QiCheckHandles.cmake. Fails unless qi handles lists its
# own handles as CSV after the header line with exit code 0, and refuses a malformed regular
# expression and an option without its value with exit code 2 and the reason on stderr.
execute_process(COMMAND "${QI}" handles -v -a -p qi.exe RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 0)
  message(FATAL_ERROR "qi handles -v -a -p qi.exe exited ${code}: ${out}${err}")
endif()
if(NOT out MATCHES "^Process,PID,Handle,Type,Access,Object,Name\r?\n(qi\\.exe,[0-9]+,0x[0-9A-F]+,[^\r\n]*\r?\n)+$")
  message(FATAL_ERROR "qi handles -v -a -p qi.exe printed:\n${out}")
endif()

execute_process(COMMAND "${QI}" handles -r "a(" RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 2 OR NOT err MATCHES "qi: invalid regular expression at character 2: ")
  message(FATAL_ERROR "qi handles -r a( exited ${code}: ${out}${err}")
endif()

execute_process(COMMAND "${QI}" handles -p RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 2 OR NOT err MATCHES "qi: -p needs a value\r?\nusage: qi ")
  message(FATAL_ERROR "qi handles -p exited ${code}: ${out}${err}")
endif()
