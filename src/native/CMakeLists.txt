qi_add_core_library(
  native
  src/bounded_open.cpp
  src/catalog_search.cpp
  src/character_kind.cpp
  src/compression.cpp
  src/console_control.cpp
  src/console_output.cpp
  src/devices.cpp
  src/directory_listing.cpp
  src/disk_counters.cpp
  src/dns_names.cpp
  src/elevation.cpp
  src/endpoint_decoders.cpp
  src/endpoints.cpp
  src/etw_calls.cpp
  src/etw_filter_events.cpp
  src/etw_owners.cpp
  src/etw_stack.cpp
  src/files.cpp
  src/folder_security.cpp
  src/folders.cpp
  src/handles.cpp
  src/helper_process.cpp
  src/https_get.cpp
  src/image_origin.cpp
  src/kits_feedback.cpp
  src/known_folder.cpp
  src/layouts/layout_check.cpp
  src/layouts/layout_readers.cpp
  src/layouts/peb_loader.cpp
  src/layouts/process_parameters.cpp
  src/layouts/system_information.cpp
  src/layouts/wow64_check.cpp
  src/loader_rules.cpp
  src/low_token.cpp
  src/modules.cpp
  src/network_names.cpp
  src/nt/ntdll.cpp
  src/nt/query_buffer.cpp
  src/open_file.cpp
  src/performance_clock.cpp
  src/pinned_file.cpp
  src/private_folder.cpp
  src/probes/layout_probes.cpp
  src/probes/nt_probes.cpp
  src/probes/probes.cpp
  src/probes/system_probes.cpp
  src/process_command_line.cpp
  src/process_info.cpp
  src/process_memory.cpp
  src/process_shield.cpp
  src/process_image.cpp
  src/processes.cpp
  src/remote_memory.cpp
  src/replace_tries.cpp
  src/replacing_file.cpp
  src/restart_event.cpp
  src/restricted_descriptor.cpp
  src/run_user.cpp
  src/reverse_name.cpp
  src/scoped_impersonation.cpp
  src/scoped_privilege.cpp
  src/services.cpp
  src/sha256.cpp
  src/signature_chain.cpp
  src/signatures.cpp
  src/stack_capture.cpp
  src/string_table.cpp
  src/symbol_helper.cpp
  src/symbol_helper_mode.cpp
  src/symbol_image.cpp
  src/symbol_messages.cpp
  src/symbol_session.cpp
  src/symbols.cpp
  src/system_info.cpp
  src/system_queries.cpp
  src/system_totals.cpp
  src/text.cpp
  src/threads.cpp
  src/token_info.cpp
  src/windows_build.cpp)
qi_write_symbol_dll_pins("${CMAKE_CURRENT_SOURCE_DIR}/src/symbol_dll_pins.h.in"
                         "${CMAKE_CURRENT_BINARY_DIR}/generated/symbol_dll_pins.h")
target_include_directories(qi_native PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}/generated")
# C6258 (TerminateThread) on the one source that ends a thread blocked in a name query: the query
# cannot be canceled, and nothing else ends it. Rule no-warning-overrides allows this exact line and
# no other.
set_source_files_properties(src/threads.cpp PROPERTIES COMPILE_OPTIONS /wd6258)
target_link_libraries(qi_native PUBLIC qi::common PRIVATE qi::wil advapi32 bcrypt crypt32 tdh
                                         winhttp wintrust)
# The Compression API (cabinet), the disk interfaces (cfgmgr32), the endpoint tables, owner lookups
# and interface counters (iphlpapi) and the name lookups (dnsapi, ws2_32).
target_link_libraries(qi_native PRIVATE cabinet cfgmgr32 dnsapi iphlpapi ws2_32)

# Test fixtures (testing/include): loads, the unlink routine and a cycle in a child's loader list
# for the module tests; loopback sockets for the endpoint tests; this process's working set and a
# thread's cycles. Its sources are here because they
# resolve ntdll exports, load modules and cast socket addresses.
qi_add_core_library(native_testing src/testing/load_observer.cpp src/testing/loopback_sockets.cpp
                     src/testing/module_fixtures.cpp src/testing/thread_cycles.cpp
                     src/testing/unlinked_module.cpp src/testing/working_set.cpp)
target_include_directories(qi_native_testing PUBLIC testing/include PRIVATE src)
target_link_libraries(qi_native_testing PUBLIC qi::common PRIVATE qi::native qi::wil ws2_32)

# Default lane; string_table_test.rc gives the executable a string table.
qi_add_test(
  native
  test/catalog_search_test.cpp
  test/character_kind_test.cpp
  test/compression_test.cpp
  test/console_output_test.cpp
  test/disk_counters_test.cpp
  test/empty_folder_test.cpp
  test/elevation_test.cpp
  test/endpoint_decoders_test.cpp
  test/endpoints_test.cpp
  test/etw_calls_test.cpp
  test/etw_stack_test.cpp
  test/files_test.cpp
  test/folders_test.cpp
  test/fuzz_corpus_test.cpp
  test/handles_test.cpp
  test/held_names_test.cpp
  test/image_origin_test.cpp
  test/inherited_security_test.cpp
  test/kits_feedback_test.cpp
  test/layout_check_test.cpp
  test/layout_table_test.cpp
  test/loader_walk_test.cpp
  test/owners_test.cpp
  test/pinned_file_test.cpp
  test/private_folder_test.cpp
  test/probes_test.cpp
  test/processes_test.cpp
  test/query_buffer_test.cpp
  test/replace_tries_test.cpp
  test/replacing_file_test.cpp
  test/restart_event_test.cpp
  test/reverse_name_test.cpp
  test/scoped_state_test.cpp
  test/services_test.cpp
  test/signature_chain_test.cpp
  test/signatures_test.cpp
  test/string_table_test.cpp
  test/string_table_test.rc
  test/symbol_helper_reply_test.cpp
  test/symbol_helper_start_test.cpp
  test/symbol_helper_test.cpp
  test/symbol_messages_test.cpp
  test/symbol_session_test.cpp
  test/system_info_test.cpp
  test/system_information_test.cpp
  test/text_test.cpp
  test/threads_test.cpp
  ../../fuzz/loader_walk/loader_walk_fuzz.cpp
  ../../fuzz/process_params/process_params_fuzz.cpp
  ../../fuzz/symbol_reply/symbol_reply_fuzz.cpp
  ../../fuzz/symbol_request/symbol_request_fuzz.cpp)
# The native harnesses are compiled in, with QI_FUZZ_REPLAY so none defines LLVMFuzzerTestOneInput;
# FuzzCorpusTest and SymbolMessagesTest replay each seed corpus through them.
target_compile_definitions(
  qi_native_test
  PRIVATE QI_FUZZ_REPLAY
          "QI_LOADER_WALK_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/loader_walk/corpus\""
          "QI_PROCESS_PARAMS_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/process_params/corpus\""
          "QI_SYMBOL_REPLY_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/symbol_reply/corpus\""
          "QI_SYMBOL_REQUEST_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/symbol_request/corpus\"")
# Each layout row and probe against this build; the module sources against this process and its
# children.
qi_add_test(
  native
  LANE native-access
  test/layout_rows_test.cpp
  test/modules_test.cpp
  test/probes_build_test.cpp
  test/suspended_process_test.cpp
  test/system_layout_test.cpp
  test/wow64_check_test.cpp)
# Elevated: SeDebugPrivilege, ETW sessions, a FAT32 VHD, a folder of the Administrators group.
qi_add_test(native LANE admin test/admin_test.cpp test/fat_volume_test.cpp
            test/inherited_security_admin_test.cpp test/shield_admin_test.cpp
            test/symbol_helper_admin_test.cpp test/image_origin_admin_test.cpp)
# The Internet: revocation data from the certificates' servers, and DNS.
qi_add_test(native LANE online test/dns_names_online_test.cpp test/signatures_online_test.cpp)
# The signature tests read the signed dbghelp.dll beside the executable and build unsigned images; the
# symbol session and helper tests load both DLLs and read the executable's own PDB.
qi_use_symbol_dlls(qi_native_test qi_native_online_test)
target_include_directories(qi_native_test PRIVATE "${PROJECT_SOURCE_DIR}/src/pe/test")
foreach(test qi_native_test qi_native_online_test)
  target_link_libraries(${test} PRIVATE crypt32)
endforeach()
# The endpoint decoder tests build replies from the iphlpapi rows.
target_link_libraries(qi_native_test PRIVATE ws2_32)

# The tests reach the private headers: NT declarations, layout tables, ETW handle adoption, the
# privilege seam.
foreach(test qi_native_test qi_native_native_access_test qi_native_admin_test
             qi_native_online_test)
  target_include_directories(${test} PRIVATE src)
  target_link_libraries(${test} PRIVATE qi::wil qi::test_support qi::native_testing advapi32)
endforeach()
