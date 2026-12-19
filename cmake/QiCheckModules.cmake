# ctest qi_modules: cmake -DQI=<qi.exe> [-DQI_SANITIZE=address] -P QiCheckModules.cmake. Fails unless
# qi modules lists its own modules as CSV after the header line with exit code 0, ntdll.dll among
# them read from the loader list, adds the facts of their files with -s -c, which makes no network
# request, and refuses a malformed regular expression with exit code 2. With QI_UNDER_COVERAGE set
# or QI_SANITIZE address, qi.exe's own row may read that its image in memory differs.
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

execute_process(COMMAND "${QI}" modules -s -c -v -p qi.exe RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 0)
  message(FATAL_ERROR "qi modules -s -c -v -p qi.exe exited ${code}: ${out}${err}")
endif()
if(NOT out MATCHES "^${header},Signature,Signer,Company,Description,File version,Mapped file\r?\n")
  message(FATAL_ERROR "qi modules -s -c -v -p qi.exe printed the header:\n${out}")
endif()
if(NOT out MATCHES "[Nn][Tt][Dd][Ll][Ll]\\.[Dd][Ll][Ll],(verified|\"verified, revocation not checked online\"),Microsoft Windows[^,\r\n]*,Microsoft Corporation,[^\r\n]+,10\\.0\\.[0-9]+\\.[0-9]+,\r?\n")
  message(FATAL_ERROR "qi modules -s -c -v -p qi.exe gives no signature of ntdll.dll:\n${out}")
endif()
# Under scripts/coverage.ps1 the coverage tool debugs qi.exe and writes breakpoints into its code;
# the ASan runtime patches the statically linked CRT functions it intercepts.
if(DEFINED ENV{QI_UNDER_COVERAGE} OR QI_SANITIZE STREQUAL "address")
  set(own "(unsigned|\"?image in memory differs from its file \\([^\",]*\\)\"?)")
else()
  set(own "unsigned")
endif()
if(NOT out MATCHES "[\\\\/]qi\\.exe,${own},")
  message(FATAL_ERROR "qi modules -s -c -v -p qi.exe does not call qi.exe ${own}:\n${out}")
endif()

execute_process(COMMAND "${QI}" modules -r "a(" RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 2 OR NOT err MATCHES "qi: invalid regular expression at character 2: ")
  message(FATAL_ERROR "qi modules -r a( exited ${code}: ${out}${err}")
endif()
