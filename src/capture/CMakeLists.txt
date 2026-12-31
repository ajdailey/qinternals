qi_add_core_library(
  capture
  src/block_names.cpp
  src/byte_ring.cpp
  src/capture.cpp
  src/capture_command_lines.cpp
  src/capture_open_keys.cpp
  src/capture_sessions.cpp
  src/capture_sink.cpp
  src/header_processes.cpp
  src/capture_specs.cpp
  src/capture_stop.cpp
  src/capture_threads.cpp
  src/command_line_reads.cpp
  src/container_processes.cpp
  src/csv_exporter.cpp
  src/csv_rows.cpp
  src/csv_space.cpp
  src/decode_support.cpp
  src/event_chunk.cpp
  src/event_names.cpp
  src/event_segment.cpp
  src/event_store.cpp
  src/event_text.cpp
  src/file_renames.cpp
  src/filter_passes.cpp
  src/hash_index.cpp
  src/kernel_decoder.cpp
  src/key_blocks.cpp
  src/key_rundown.cpp
  src/losses.cpp
  src/lru_slots.cpp
  src/manifest_decoders.cpp
  src/merge_file_events.cpp
  src/merge_other_events.cpp
  src/merge_pump.cpp
  src/merger.cpp
  src/module_list.cpp
  src/name_table.cpp
  src/open_key_names.cpp
  src/open_objects.cpp
  src/operation_pairs.cpp
  src/own_handles.cpp
  src/payload_fields.cpp
  src/path_name_use.cpp
  src/process_tracker.cpp
  src/qic_index.cpp
  src/qic_reader.cpp
  src/qic_records.cpp
  src/qic_sections.cpp
  src/qic_segment_reader.cpp
  src/qic_segment_writer.cpp
  src/qic_writer.cpp
  src/read_bounds.cpp
  src/record_channel.cpp
  src/record_text.cpp
  src/registry_records.cpp
  src/reorder_window.cpp
  src/stack_index.cpp
  src/string_pool.cpp
  src/system_capture_backend.cpp
  src/system_capture_environment.cpp
  src/text_cache.cpp
  src/unconfirmed_renames.cpp)
target_link_libraries(
  qi_capture
  PUBLIC qi::common qi::native qi::workers qi::etw
  PRIVATE qi::snapshot qi::names qi::wil)

# Default lane: the queue and channel, loss accounting, every decoder over synthetic events, the
# sink, the start and stop sequence over a fake backend, and the etw_payload seed corpus (the
# committed Kernel-Network seeds and the classic seeds this test generates into the preset's build
# directory) through its harness, and so the qic_load corpus; the capture file read back and made
# wrong.
qi_add_test(
  capture
  test/block_names_test.cpp
  test/capture_key_wait_test.cpp
  test/capture_open_keys_test.cpp
  test/capture_sessions_test.cpp
  test/capture_sink_test.cpp
  test/header_processes_test.cpp
  test/capture_stop_test.cpp
  test/capture_store_test.cpp
  test/capture_test.cpp
  test/command_line_reads_test.cpp
  test/csv_exporter_test.cpp
  test/csv_rows_test.cpp
  test/csv_space_test.cpp
  test/event_store_test.cpp
  test/event_text_test.cpp
  test/front_list_test.cpp
  test/fuzz_corpus_test.cpp
  test/kernel_decoder_test.cpp
  test/kernel_layouts_test.cpp
  test/key_evidence_test.cpp
  test/key_rundown_test.cpp
  test/losses_test.cpp
  test/manifest_decoders_test.cpp
  test/merge_command_line_test.cpp
  test/merge_containers_test.cpp
  test/merge_files_test.cpp
  test/merge_images_test.cpp
  test/key_blocks_test.cpp
  test/merge_key_blocks_test.cpp
  test/merge_memory_test.cpp
  test/merge_names_test.cpp
  test/merge_network_test.cpp
  test/merge_open_keys_test.cpp
  test/merge_order_test.cpp
  test/merge_process_test.cpp
  test/merge_pump_test.cpp
  test/merge_registry_test.cpp
  test/merge_stack_modules_test.cpp
  test/merge_stacks_test.cpp
  test/name_table_test.cpp
  test/operation_pairs_test.cpp
  test/own_handles_test.cpp
  test/qic_fuzz_test.cpp
  test/qic_changes.cpp
  test/qic_format_test.cpp
  test/qic_parts.cpp
  test/qic_reader_test.cpp
  test/qic_writer_test.cpp
  test/read_bounds_test.cpp
  test/record_channel_test.cpp
  test/spsc_queue_test.cpp
  test/stack_index_test.cpp
  test/text_cache_test.cpp
  ../../fuzz/etw_payload/etw_payload_fuzz.cpp
  ../../fuzz/qic_load/qic_load_fuzz.cpp)
target_compile_definitions(
  qi_capture_test
  PRIVATE QI_FUZZ_REPLAY "QI_ETW_PAYLOAD_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/etw_payload/corpus\""
          "QI_ETW_PAYLOAD_GENERATED=L\"${CMAKE_BINARY_DIR}/fuzz-seeds/etw_payload\""
          "QI_QIC_FORMAT_DOCUMENT=L\"${CMAKE_CURRENT_SOURCE_DIR}/docs/qic-format.md\""
          "QI_QIC_LOAD_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/qic_load/corpus\""
          "QI_QIC_LOAD_GENERATED=L\"${CMAKE_BINARY_DIR}/fuzz-seeds/qic_load\"")
target_include_directories(qi_capture_test PRIVATE src test
                                                   "${PROJECT_SOURCE_DIR}/fuzz/etw_payload"
                                                   "${PROJECT_SOURCE_DIR}/fuzz/qic_load")
target_link_libraries(qi_capture_test PRIVATE qi::test_support qi::native_testing qi::paths)

# Elevated: both capture sessions on this system, the open-handle snapshot and every stop path; the
# whole capture's rows for a fixture's actions.
qi_add_test(capture LANE admin test/admin_test.cpp test/capture_rows_admin_test.cpp
            test/key_names_admin_test.cpp)
target_include_directories(qi_capture_admin_test PRIVATE test)
target_link_libraries(qi_capture_admin_test PRIVATE qi::test_support qi::native_testing qi::snapshot
                                                    qi::names qi::wil)

# The merge and store at a capture's rate, run by hand and not a test: qi_capture_bench
# [records per second] [seconds].
qi_add_executable(qi_capture_bench CORE test/bench/bench_records.cpp test/bench/merge_bench.cpp)
target_include_directories(qi_capture_bench PRIVATE src)
target_link_libraries(qi_capture_bench PRIVATE qi::capture qi::workers qi::native_testing)
