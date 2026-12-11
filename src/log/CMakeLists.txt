qi_add_core_library(log src/command_line.cpp src/diagnostics.cpp src/line_format.cpp src/log.cpp
                    src/log_files.cpp src/prune.cpp src/zip.cpp)
target_link_libraries(qi_log PUBLIC qi::common qi::native PRIVATE qi::wil)

qi_add_test(
  log
  test/command_line_test.cpp
  test/diagnostics_test.cpp
  test/line_format_test.cpp
  test/log_file_test.cpp
  test/log_test.cpp
  test/writer_test.cpp
  ../../fuzz/cmdline/cmdline_fuzz.cpp)
# Workers runs the writer thread in tests, as in the programs.
target_link_libraries(qi_log_test PRIVATE qi::test_support qi::workers qi::wil)
# The cmdline fuzz target's seed corpus, replayed by CommandLineTest through the harness.
target_compile_definitions(qi_log_test
                           PRIVATE "QI_CMDLINE_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/cmdline/corpus\"")
