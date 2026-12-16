# ctest qi_version: cmake -DQI=<qi.exe> -P QiCheckVersion.cmake. Fails unless qi --version exits
# 0, prints nothing to stderr, and prints the About title and the five fact lines, the
# symbol DLLs loaded from qi.exe's own folder.
execute_process(COMMAND "${QI}" --version RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 0)
  message(FATAL_ERROR "qi --version exited ${code}: ${out}${err}")
endif()
if(NOT err STREQUAL "")
  message(FATAL_ERROR "qi --version wrote to stderr: ${err}")
endif()
set(line "[^\r\n]+\r?\n")
if(NOT out MATCHES "^QInternals [0-9.]+\r?\nVersion: ${line}Windows: [^\r\n]+, build [0-9.]+, (x64|ARM64)\r?\nProcess: (x64|ARM64)( on ARM64)?, (elevated|not elevated), SeDebugPrivilege (enabled|not enabled|not held)\r?\nSettings: [^\r\n]+ \\(portable (on|off)\\)\r?\nSymbols: [^\r\n]+\r?\n$")
  message(FATAL_ERROR "qi --version printed:\n${out}")
endif()

get_filename_component(folder "${QI}" DIRECTORY)
file(TO_NATIVE_PATH "${folder}" folder)
string(REGEX REPLACE "^.*\nSymbols: dbghelp\\.dll [0-9.]+, symsrv\\.dll [0-9.]+, msdia140\\.dll [0-9.]+ in (.+[^\r])\r?\n$" "\\1" loaded "${out}")
string(TOLOWER "${loaded}" loaded)
string(TOLOWER "${folder}" expected)
if(NOT loaded STREQUAL expected)
  message(FATAL_ERROR "qi --version names symbol DLLs in ${loaded}, not ${expected}:\n${out}")
endif()
