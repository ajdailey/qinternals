qi_add_executable(qi CORE main.cpp capture_run.cpp qi.rc)
target_link_libraries(qi PRIVATE qi::common qi::native qi::workers qi::log qi::startup
                                 qi::services qi::cli qi::etw qi::enrich qi::wil)
qi_use_symbol_dlls(qi)
add_dependencies(qi_startup_test qi)
# The admin lane runs qi capture.
add_dependencies(qi_cli_admin_test qi)

# qi --version: exit code 0, no stderr, the About title and facts; qi handles and qi modules: this
# process's own handles and modules as CSV, and a refused pattern (the fuzz build does not build qi).
if(NOT QI_SANITIZE STREQUAL "fuzzer")
  add_test(NAME qi_version COMMAND "${CMAKE_COMMAND}" "-DQI=$<TARGET_FILE:qi>" -P
                                   "${PROJECT_SOURCE_DIR}/cmake/QiCheckVersion.cmake")
  add_test(NAME qi_handles COMMAND "${CMAKE_COMMAND}" "-DQI=$<TARGET_FILE:qi>" -P
                                   "${PROJECT_SOURCE_DIR}/cmake/QiCheckHandles.cmake")
  add_test(NAME qi_modules COMMAND "${CMAKE_COMMAND}" "-DQI=$<TARGET_FILE:qi>"
                                   "-DQI_SANITIZE=${QI_SANITIZE}" -P
                                   "${PROJECT_SOURCE_DIR}/cmake/QiCheckModules.cmake")
  # qi network -n -v: a loopback listener of the script's PowerShell child.
  add_test(NAME qi_network COMMAND "${CMAKE_COMMAND}" "-DQI=$<TARGET_FILE:qi>" -P
                                   "${PROJECT_SOURCE_DIR}/cmake/QiCheckNetwork.cmake")
  # qi capture's refused command lines; the admin lane records.
  add_test(NAME qi_capture COMMAND "${CMAKE_COMMAND}" "-DQI=$<TARGET_FILE:qi>" -P
                                   "${PROJECT_SOURCE_DIR}/cmake/QiCheckCapture.cmake")
endif()
