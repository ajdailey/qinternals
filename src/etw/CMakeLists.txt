qi_add_core_library(etw src/clean_stale.cpp src/consumer.cpp src/kernel_network.cpp
                    src/payload_reader.cpp src/schema_cache.cpp src/session.cpp src/session_name.cpp)
target_link_libraries(qi_etw PUBLIC qi::common qi::native qi::workers)

# Default lane: names, payloads, schemas, decoding and stale-session selection over fakes, the
# consumer over a fake source on Workers, and the etw_payload seed corpus through its harness.
qi_add_test(
  etw
  test/clean_stale_test.cpp
  test/consumer_test.cpp
  test/fuzz_corpus_test.cpp
  test/kernel_network_test.cpp
  test/payload_reader_test.cpp
  test/schema_cache_test.cpp
  test/session_name_test.cpp
  ../../fuzz/etw_payload/etw_payload_fuzz.cpp)
target_compile_definitions(
  qi_etw_test PRIVATE QI_FUZZ_REPLAY
                      "QI_ETW_PAYLOAD_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/etw_payload/corpus\"")
target_include_directories(qi_etw_test PRIVATE test "${PROJECT_SOURCE_DIR}/fuzz/etw_payload")
target_link_libraries(qi_etw_test PRIVATE qi::test_support)

# Elevated: real sessions, their consumer, and stale sessions planted for CleanStale.
qi_add_test(etw LANE admin test/admin_test.cpp)
target_link_libraries(qi_etw_admin_test PRIVATE qi::test_support qi::native_testing qi::wil)
