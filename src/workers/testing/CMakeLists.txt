# The main() of every QInternals test executable (qi_add_test links it through QI_TEST_MAIN in
# place of GoogleTest's): GoogleTest with the hang watchdog. Under src/workers because the
# watchdog starts a thread of its own, outside the Workers under test.
qi_add_core_library(test_main src/hang_watchdog.cpp src/test_main.cpp)
target_link_libraries(qi_test_main PUBLIC GTest::gtest PRIVATE qi::native)
