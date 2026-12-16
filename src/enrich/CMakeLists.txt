qi_add_core_library(enrich src/symbol_engine.cpp)
target_link_libraries(qi_enrich PUBLIC qi::common qi::native qi::workers PRIVATE qi::pe qi::wil)

# The tests load the symbol DLLs from their own folder, and read their own PDB. qi_fixture_plain.dll
# is the DLL they plant under another name.
qi_add_test(enrich test/symbol_engine_test.cpp test/symbol_feedback_test.cpp)
target_link_libraries(qi_enrich_test PRIVATE qi::test_support qi::native_testing qi::wil advapi32)
qi_use_symbol_dlls(qi_enrich_test)
