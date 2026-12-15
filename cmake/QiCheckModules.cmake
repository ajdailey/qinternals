# ctest qi_modules: cmake -DQI=<qi.exe> -P QiCheckModules.cmake. Fails unless qi modules lists its
# own modules as CSV after the header line with exit code 0, ntdll.dll among them read from the
# loader list, and refuses a malformed regular expression with exit code 2.
execute_process(COMMAND "${QI}" modules -v -p qi.exe RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 0)
  message(FATAL_ERROR "qi modules -v -p qi.exe exited ${code}: ${out}${err}")
endif()
set(header "Process,PID,Base,Size,Kind,Architecture,Relocation,Preferred base,Lists,Load count,Load reason,Path")
if(NOT out MATCHES "^${header}\r?\n(qi\\.exe,[0-9]+,0x[0-9A-F]+,0x[0-9A-F]+,[^\r\n]*\r?\n)+$")
  message(FATAL_ERROR "qi modules -v -p qi.exe printed:\n${out}")
endif()
if(NOT out MATCHES "\nqi\\.exe,[0-9]+,0x[0-9A-F]+,0x[0-9A-F]+,image,[^,]+,[^,]+,0x[0-9A-F]+,native,[0-9]+,[^,]+,[^\r\n]*[Nn][Tt][Dd][Ll][Ll]\\.[Dd][Ll][Ll]\r?\n")
  message(FATAL_ERROR "qi modules -v -p qi.exe lists no ntdll.dll from the loader list:\n${out}")
endif()

execute_process(COMMAND "${QI}" modules -r "a(" RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 2 OR NOT err MATCHES "qi: invalid regular expression at character 2: ")
  message(FATAL_ERROR "qi modules -r a( exited ${code}: ${out}${err}")
endif()
