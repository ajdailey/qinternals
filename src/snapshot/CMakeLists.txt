# The snapshot values (process_snapshot.h, system_snapshot.h, arranged_rows.h, column_choice.h,
# column_layout.h, network_columns.h, dotnet.h, endpoint_snapshot.h, file_facts_map.h, highlight.h,
# heatmap.h, process_activity.h) and the GuiResources seam are a model library of their own, over enrich's: rows sort by and show what was
# checked of their files.
qi_add_model_library(snapshot_model)
target_link_libraries(qi_snapshot_model INTERFACE qi::common qi::native qi::enrich_model)

qi_add_core_library(
  snapshot
  src/account_names.cpp
  src/arrange.cpp
  src/column_layout.cpp
  src/dotnet_detector.cpp
  src/endpoint_diff.cpp
  src/endpoint_join.cpp
  src/endpoint_snapshotter.cpp
  src/handle_snapshotter.cpp
  src/header_cache.cpp
  src/heatmap.cpp
  src/highlight.cpp
  src/module_join.cpp
  src/module_snapshotter.cpp
  src/network_columns.cpp
  src/process_handle_cache.cpp
  src/process_snapshotter.cpp
  src/sort_values.cpp
  src/sources.cpp
  src/system_snapshot.cpp
  src/toolhelp_process_list.cpp)
target_link_libraries(qi_snapshot PUBLIC qi::snapshot_model qi::common qi::native qi::workers
                                         qi::paths qi::pe qi::etw PRIVATE qi::wil)

qi_add_test(
  snapshot
  test/arrange_files_test.cpp
  test/arrange_test.cpp
  test/arrange_traffic_test.cpp
  test/column_layout_test.cpp
  test/dotnet_detector_test.cpp
  test/endpoint_diff_test.cpp
  test/endpoint_lifecycle_test.cpp
  test/endpoint_snapshotter_test.cpp
  test/handle_cache_test.cpp
  test/handle_snapshot_test.cpp
  test/header_cache_test.cpp
  test/highlight_test.cpp
  test/module_join_test.cpp
  test/module_snapshot_test.cpp
  test/network_columns_test.cpp
  test/process_activity_test.cpp
  test/process_snapshot_test.cpp
  test/row_bytes_test.cpp
  test/system_snapshot_test.cpp
  test/system_totals_live_test.cpp
  test/system_totals_test.cpp
  test/system_views_test.cpp
  test/toolhelp_list_test.cpp)
# header_cache_test.cpp, module_join_test.cpp and endpoint_diff_test.cpp reach src/header_cache.h,
# src/module_join.h and src/endpoint_join.h.
target_include_directories(qi_snapshot_test PRIVATE src)
target_link_libraries(qi_snapshot_test PRIVATE qi::test_support qi::native_testing qi::wil)
# Elevated: every Toolhelp process in the process list.
qi_add_test(snapshot LANE admin test/admin_test.cpp)
target_link_libraries(qi_snapshot_admin_test PRIVATE qi::test_support qi::wil)
