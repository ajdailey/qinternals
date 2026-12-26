qi_add_core_library(
  etw
  src/classic_events.cpp
  src/classic_layouts.cpp
  src/clean_stale.cpp
  src/consumer.cpp
  src/kernel_disk.cpp
  src/kernel_network.cpp
  src/map_file_rundown.cpp
  src/payload_reader.cpp
  src/rundown_collector.cpp
  src/rundown_session.cpp
  src/schema_cache.cpp
  src/session.cpp
  src/session_backend.cpp
  src/session_name.cpp
  src/session_lock.cpp)
target_link_libraries(qi_etw PUBLIC qi::common qi::native qi::workers PRIVATE qi::wil)

# Default lane: names, payloads, schemas, classic payloads, decoding, stale-session selection and
# the rundown's collection and sharing over fakes, and the consumer over a fake source on Workers.
qi_add_test(
  etw
  test/classic_events_test.cpp
  test/classic_layouts_test.cpp
  test/clean_stale_test.cpp
  test/consumer_test.cpp
  test/kernel_disk_test.cpp
  test/kernel_network_test.cpp
  test/map_file_rundown_run_test.cpp
  test/map_file_rundown_test.cpp
  test/payload_reader_test.cpp
  test/rundown_collector_test.cpp
  test/rundown_session_test.cpp
  test/schema_cache_test.cpp
  test/session_name_test.cpp
  test/session_test.cpp
  test/session_lock_test.cpp)
target_include_directories(qi_etw_test PRIVATE src test)
target_link_libraries(qi_etw_test PRIVATE qi::test_support)

# Elevated: real sessions, their consumer, stale sessions planted for CleanStale, and the built-in
# classic layouts against TDH's.
qi_add_test(etw LANE admin test/admin_test.cpp test/classic_layouts_admin_test.cpp)
target_link_libraries(qi_etw_admin_test PRIVATE qi::test_support qi::native_testing qi::wil)
