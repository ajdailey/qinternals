# The fixture DLLs of the module tests. qi_fixture_plain is a dynamic-base DLL; qi_fixture_base_a
# and qi_fixture_base_b share the preferred base 0x10000000 without /DYNAMICBASE, so whichever
# loads second is moved: a forced relocation (P4 L2).
qi_add_test_dll(qi_fixture_plain fixture_dll.cpp)
set(fixtures qi_fixture_plain)
if(QI_ARCH STREQUAL "x64")
  qi_add_test_dll(qi_fixture_base_a fixture_dll.cpp BASE 0x10000000)
  qi_add_test_dll(qi_fixture_base_b fixture_dll.cpp BASE 0x10000000)
  list(APPEND fixtures qi_fixture_base_a qi_fixture_base_b)
endif()
foreach(test qi_native_test qi_native_native_access_test qi_snapshot_test qi_enrich_test)
  add_dependencies(${test} ${fixtures})
endforeach()
