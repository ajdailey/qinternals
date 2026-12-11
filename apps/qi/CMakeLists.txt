qi_add_executable(qi CORE main.cpp qi.rc)
target_link_libraries(qi PRIVATE qi::common qi::native qi::workers qi::log qi::startup qi::wil)

# qi --version: exit code 0, no stderr, the About title and facts (the fuzz build does not build
# qi).
if(NOT QI_SANITIZE STREQUAL "fuzzer")
  add_test(NAME qi_version COMMAND "${CMAKE_COMMAND}" "-DQI=$<TARGET_FILE:qi>" -P
                                   "${PROJECT_SOURCE_DIR}/cmake/QiCheckVersion.cmake")
endif()
