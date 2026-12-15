# Test helpers for core test executables. GdiUserCountGuard calls user32, so it is a ui library
# of its own (ui/), linked only by GUI test executables.
qi_add_core_library(
  test_support
  src/child_process.cpp
  src/emulation.cpp
  src/ended_gui_threads.cpp
  src/handle_count_guard.cpp
  src/manual_dispatcher.cpp
  src/qi_threads.cpp
  src/recording_log_sink.cpp
  src/scoped_temp_dir.cpp)
target_link_libraries(qi_test_support PUBLIC GTest::gtest qi::common qi::workers PRIVATE qi::native
                                                                                   qi::wil)
qi_add_test(test_support test/ended_gui_threads_test.cpp test/handle_count_guard_test.cpp
            test/scoped_temp_dir_test.cpp)
target_link_libraries(qi_test_support_test PRIVATE qi::wil)

add_subdirectory(modules)
add_subdirectory(ui)
