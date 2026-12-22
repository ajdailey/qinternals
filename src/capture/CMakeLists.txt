qi_add_core_library(
  capture
  src/byte_ring.cpp
  src/capture_sessions.cpp
  src/capture_sink.cpp
  src/capture_specs.cpp
  src/capture_stop.cpp
  src/decode_support.cpp
  src/kernel_decoder.cpp
  src/losses.cpp
  src/manifest_decoders.cpp
  src/open_objects.cpp
  src/payload_fields.cpp
  src/record_channel.cpp
  src/system_capture_backend.cpp)
target_link_libraries(qi_capture PUBLIC qi::common qi::native qi::workers qi::etw PRIVATE qi::snapshot
                                                                                       qi::names)

# Default lane: the queue and channel, loss accounting, every decoder over synthetic events, the
# sink, the start and stop sequence over a fake backend, and the etw_payload seed corpus (the
# committed Kernel-Network seeds and the classic seeds this test generates into the preset's build
# directory) through its harness.
qi_add_test(
  capture
  test/capture_sessions_test.cpp
  test/capture_sink_test.cpp
  test/capture_stop_test.cpp
  test/fuzz_corpus_test.cpp
  test/kernel_decoder_test.cpp
  test/losses_test.cpp
  test/manifest_decoders_test.cpp
  test/record_channel_test.cpp
  test/spsc_queue_test.cpp
  ../../fuzz/etw_payload/etw_payload_fuzz.cpp)
target_compile_definitions(
  qi_capture_test
  PRIVATE QI_FUZZ_REPLAY "QI_ETW_PAYLOAD_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/etw_payload/corpus\""
          "QI_ETW_PAYLOAD_GENERATED=L\"${CMAKE_BINARY_DIR}/fuzz-seeds/etw_payload\"")
target_include_directories(qi_capture_test PRIVATE test "${PROJECT_SOURCE_DIR}/fuzz/etw_payload")
target_link_libraries(qi_capture_test PRIVATE qi::test_support)

# Elevated: both capture sessions on this system, the open-handle snapshot and every stop path.
qi_add_test(capture LANE admin test/admin_test.cpp)
target_include_directories(qi_capture_admin_test PRIVATE test)
target_link_libraries(qi_capture_admin_test PRIVATE qi::test_support qi::native_testing qi::snapshot
                                                    qi::names qi::wil)
