# ctest qi_version: cmake -DQI=<qi.exe> -P QiCheckVersion.cmake. Fails unless qi --version exits
# 0, prints nothing to stderr, and prints the About title and the four fact lines.
execute_process(COMMAND "${QI}" --version RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 0)
  message(FATAL_ERROR "qi --version exited ${code}: ${out}${err}")
endif()
if(NOT err STREQUAL "")
  message(FATAL_ERROR "qi --version wrote to stderr: ${err}")
endif()
set(line "[^\r\n]+\r?\n")
if(NOT out MATCHES "^QInternals [0-9.]+\r?\nVersion: ${line}Windows: [^\r\n]+, build [0-9.]+, (x64|ARM64)\r?\nProcess: (x64|ARM64)( on ARM64)?, (elevated|not elevated), SeDebugPrivilege (enabled|not enabled|not held)\r?\nSettings: [^\r\n]+ \\(portable (on|off)\\)\r?\n$")
  message(FATAL_ERROR "qi --version printed:\n${out}")
endif()
