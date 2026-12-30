# Components are PRIVATE: a controller reaches their values (the model libraries) through these
# headers, never their calls.
qi_add_core_library(
  services
  src/ambient_process_service.cpp
  src/busy.cpp
  src/capture_file.cpp
  src/capture_service.cpp
  src/counting.cpp
  src/disk_counters.cpp
  src/disk_counters_service.cpp
  src/dotnet_service.cpp
  src/endpoint_table_report.cpp
  src/event_rates.cpp
  src/file_answers.cpp
  src/file_facts_service.cpp
  src/handle_filter.cpp
  src/handle_order.cpp
  src/handle_service.cpp
  src/launch_calls.cpp
  src/mapped_name.cpp
  src/module_checks.cpp
  src/module_filter.cpp
  src/module_order.cpp
  src/module_search.cpp
  src/module_service.cpp
  src/network_arrange.cpp
  src/network_counters.cpp
  src/network_counters_service.cpp
  src/network_service.cpp
  src/network_text.cpp
  src/network_view_setting.cpp
  src/processes_view_setting.cpp
  src/restart.cpp
  src/shared_settings.cpp
  src/shell_services.cpp
  src/symbols.cpp
  src/system_capture_service.cpp
  src/system_counter_source.cpp
  src/time_text.cpp
  src/token_accounts.cpp
  src/verdict_text.cpp)
target_link_libraries(
  qi_services
  PUBLIC qi::common qi::workers qi::snapshot_model qi::history_model qi::names_model qi::query_model
         qi::enrich_model
  PRIVATE qi::capture
          qi::enrich
          qi::etw
          qi::history
          qi::snapshot
          qi::names
          qi::paths
          qi::query
          qi::log
          qi::settings
          qi::startup
          qi::native
          qi::wil)

# services_test.rc gives the executable the About and verdict string tables; qi::startup gives rc.exe
# the About ids.
qi_add_test(
  services
  test/abandonable_call_test.cpp
  test/busy_test.cpp
  test/capture_file_test.cpp
  test/capture_load_test.cpp
  test/capture_rows_test.cpp
  test/capture_service_test.cpp
  test/capture_start_test.cpp
  test/delivery_test.cpp
  test/disk_counters_test.cpp
  test/disk_counting_test.cpp
  test/dotnet_service_test.cpp
  test/endpoint_table_report_test.cpp
  test/event_rates_test.cpp
  test/file_facts_service_test.cpp
  test/found_bytes_test.cpp
  test/handle_service_test.cpp
  test/held_settings_test.cpp
  test/mapped_name_test.cpp
  test/module_checks_test.cpp
  test/module_search_test.cpp
  test/module_service_test.cpp
  test/network_arrange_test.cpp
  test/network_counters_test.cpp
  test/network_counting_test.cpp
  test/network_order_test.cpp
  test/network_service_test.cpp
  test/network_text_test.cpp
  test/network_view_setting_test.cpp
  test/process_file_test.cpp
  test/process_service_test.cpp
  test/processes_view_setting_test.cpp
  test/services_test.rc
  test/setting_keys_test.cpp
  test/shared_settings_test.cpp
  test/shell_launch_test.cpp
  test/shell_services_test.cpp
  test/symbol_service_test.cpp
  test/time_text_test.cpp
  test/token_accounts_test.cpp
  test/verdict_text_test.cpp
  test/view_settings_corpus_test.cpp
  ../../fuzz/view_settings/view_settings_fuzz.cpp)
# The view_settings fuzz target's harness and seeds, for ViewSettingsCorpusTest.
target_compile_definitions(
  qi_services_test
  PRIVATE QI_FUZZ_REPLAY "QI_VIEW_SETTINGS_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/view_settings/corpus\"")
# enricher_fakes.h and rename_probe.h come from the enrich tests, fake_capture_backend.h from the
# capture tests, kernel_network_payloads.h from the etw tests, debug_builder.h from the pe tests.
target_include_directories(qi_services_test PRIVATE src "${PROJECT_SOURCE_DIR}/src/capture/test"
                                                    "${PROJECT_SOURCE_DIR}/src/enrich/test"
                                                    "${PROJECT_SOURCE_DIR}/src/etw/test"
                                                    "${PROJECT_SOURCE_DIR}/src/pe/test")
target_link_libraries(qi_services_test PRIVATE qi::test_support qi::native_testing qi::history
                                               qi::snapshot qi::log
                                               qi::settings qi::startup qi::query qi::names qi::enrich
                                               qi::etw qi::capture qi::wil)

# Elevated: the counters sessions on this system.
qi_add_test(services LANE admin test/disk_counters_admin_test.cpp
            test/network_counters_admin_test.cpp)
target_include_directories(qi_services_admin_test PRIVATE src)
target_link_libraries(qi_services_admin_test PRIVATE qi::test_support qi::native_testing qi::etw
                                                     qi::native qi::wil)
