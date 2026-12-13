# qi.exe's console presentation: the views of its commands over the controllers.
qi_add_core_library(cli src/handles_command.cpp src/handles_output.cpp)
target_link_libraries(qi_cli PUBLIC qi::common qi::controllers qi::log PRIVATE qi::native)

qi_add_test(cli test/handles_command_test.cpp test/handles_output_test.cpp)
target_link_libraries(qi_cli_test PRIVATE qi::test_support qi::workers qi::native)
