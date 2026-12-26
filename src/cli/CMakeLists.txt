# qi.exe's console presentation: the views of its commands over the controllers.
qi_add_core_library(
  cli
  src/capture_command.cpp
  src/capture_output.cpp
  src/format_text.cpp
  src/handles_command.cpp
  src/handles_output.cpp
  src/modules_command.cpp
  src/modules_output.cpp
  src/network_command.cpp
  src/network_output.cpp
  src/pid_text.cpp)
target_link_libraries(qi_cli PUBLIC qi::common qi::controllers qi::log PRIVATE qi::native)

qi_add_test(
  cli
  test/capture_command_test.cpp
  test/capture_output_test.cpp
  test/handles_command_test.cpp
  test/handles_output_test.cpp
  test/modules_command_test.cpp
  test/modules_output_test.cpp
  test/network_command_test.cpp
  test/network_output_test.cpp)
# capture_fakes.h comes from the controllers tests.
target_include_directories(qi_cli_test PRIVATE "${PROJECT_SOURCE_DIR}/src/controllers/test")
target_link_libraries(qi_cli_test PRIVATE qi::test_support qi::workers qi::native)

# Elevated: qi capture as a process, its file and every way it ends.
qi_add_test(cli LANE admin test/capture_admin_test.cpp)
target_include_directories(qi_cli_admin_test PRIVATE "${PROJECT_SOURCE_DIR}/src/capture/test")
target_link_libraries(qi_cli_admin_test PRIVATE qi::test_support qi::native qi::native_testing
                                                qi::etw qi::wil)
