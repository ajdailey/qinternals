# Controllers run on the UI thread: qi_add_controller_library force-includes the UI-thread bans.
# They link services and the model libraries only, never a component.
qi_add_controller_library(
  controllers
  src/about_controller.cpp
  src/capture_controller.cpp
  src/controller_base.cpp
  src/counter_tracker.cpp
  src/dotnet_tracker.cpp
  src/file_facts_tracker.cpp
  src/handles_controller.cpp
  src/log_controller.cpp
  src/modules_checks.cpp
  src/modules_controller.cpp
  src/network_choices.cpp
  src/network_controller.cpp
  src/process_handles_controller.cpp
  src/process_modules_controller.cpp
  src/processes_choices.cpp
  src/processes_controller.cpp
  src/processes_counters.cpp
  src/processes_files.cpp
  src/selection_query.cpp
  src/shell_controller.cpp
  src/signatures_controller.cpp
  src/symbols_controller.cpp
  src/system_figures.cpp
  src/tasks.cpp)
target_link_libraries(qi_controllers PUBLIC qi::common qi::services qi::history_model
                                             qi::names_model qi::query_model)

qi_add_test(
  controllers
  test/busy_coverage_test.cpp
  test/capture_controller_test.cpp
  test/dotnet_tracker_test.cpp
  test/file_facts_tracker_test.cpp
  test/handles_controller_test.cpp
  test/modules_checks_test.cpp
  test/modules_controller_test.cpp
  test/network_choices_test.cpp
  test/network_controller_test.cpp
  test/network_counters_controller_test.cpp
  test/process_handles_controller_test.cpp
  test/process_modules_controller_test.cpp
  test/processes_arrangement_test.cpp
  test/processes_choices_test.cpp
  test/processes_controller_test.cpp
  test/processes_counter_cells_test.cpp
  test/processes_counters_test.cpp
  test/processes_files_test.cpp
  test/shell_controllers_test.cpp
  test/shell_restart_test.cpp
  test/signatures_controller_test.cpp
  test/symbols_controller_test.cpp)
target_link_libraries(qi_controllers_test PRIVATE qi::test_support)
# BusyCoverageTest reads the product sources under src and apps.
target_compile_definitions(qi_controllers_test PRIVATE "QI_SOURCE_DIR=L\"${PROJECT_SOURCE_DIR}\"")
