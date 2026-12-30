# The facts of a file (file_facts.h) and an address's name (address_name.h) are a model library of
# their own.
qi_add_model_library(enrich_model)
target_link_libraries(qi_enrich_model INTERFACE qi::common qi::native qi::paths)

qi_add_core_library(
  enrich
  src/address_names.cpp
  src/check_queue.cpp
  src/enricher.cpp
  src/facts_cache.cpp
  src/image_compare.cpp
  src/image_regions.cpp
  src/image_relocations.cpp
  src/file_source.cpp
  src/image_headers.cpp
  src/process_file_check.cpp
  src/symbol_cache.cpp
  src/symbol_downloader.cpp
  src/symbol_engine.cpp
  src/symbol_server.cpp
  src/verdict.cpp
  src/version_facts.cpp)
target_link_libraries(qi_enrich PUBLIC qi::enrich_model qi::common qi::native qi::workers qi::paths
                                       qi::pe PRIVATE qi::wil)
# AddressNames takes the endpoint snapshot's addresses.
target_link_libraries(qi_enrich PUBLIC qi::snapshot_model)

# The tests load the symbol DLLs from their own folder, and read their own PDB. qi_fixture_plain.dll
# is the DLL they plant under another name. A loopback listener stands for a symbol server that
# never answers (ws2_32).
qi_add_test(
  enrich
  test/address_names_test.cpp
  test/check_queue_test.cpp
  test/enricher_process_test.cpp
  test/enricher_test.cpp
  test/enricher_shutdown_test.cpp
  test/facts_cache_test.cpp
  test/image_compare_test.cpp
  test/image_regions_test.cpp
  test/process_file_check_test.cpp
  test/symbol_download_engine_test.cpp
  test/symbol_downloader_test.cpp
  test/symbol_engine_test.cpp
  test/symbol_feedback_test.cpp
  test/symbol_server_test.cpp
  test/system_files_test.cpp
  test/verdict_test.cpp
  test/version_facts_test.cpp)
# The Internet: ntdll.pdb from Microsoft's symbol server.
qi_add_test(enrich LANE online test/symbol_server_online_test.cpp)
# The private queue and cache, and pe_builder.h's images.
foreach(test qi_enrich_test qi_enrich_online_test)
  target_include_directories(${test} PRIVATE src "${PROJECT_SOURCE_DIR}/src/pe/test")
  target_link_libraries(${test} PRIVATE qi::test_support qi::native_testing qi::wil advapi32)
endforeach()
target_link_libraries(qi_enrich_test PRIVATE ws2_32)
qi_use_symbol_dlls(qi_enrich_test qi_enrich_online_test)
