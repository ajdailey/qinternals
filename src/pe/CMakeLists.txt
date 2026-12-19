qi_add_core_library(pe src/debug_info.cpp src/dynamic_relocations.cpp src/packed_image.cpp
                    src/pe_image.cpp src/resource_directory.cpp src/version_resource.cpp)
target_link_libraries(qi_pe PUBLIC qi::common)

# The three harnesses are compiled in, with QI_FUZZ_REPLAY so none defines LLVMFuzzerTestOneInput;
# PeCorpusTest replays each seed corpus through them.
qi_add_test(
  pe
  test/debug_info_test.cpp
  test/packed_image_test.cpp
  test/pe_corpus_test.cpp
  test/pe_image_test.cpp
  test/relocations_test.cpp
  ../../fuzz/pdb_info/pdb_info_fuzz.cpp
  ../../fuzz/pe_headers/pe_headers_fuzz.cpp
  ../../fuzz/pe_version/pe_version_fuzz.cpp)
target_link_libraries(qi_pe_test PRIVATE qi::test_support)
target_compile_definitions(
  qi_pe_test PRIVATE QI_FUZZ_REPLAY
                     "QI_PE_HEADERS_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/pe_headers/corpus\""
                     "QI_PE_VERSION_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/pe_version/corpus\""
                     "QI_PDB_INFO_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/pdb_info/corpus\"")
