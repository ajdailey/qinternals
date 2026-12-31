cmake_minimum_required(VERSION 3.28)

# The product version: version.h, the version resources and qi --version read it from here.
project(QInternals VERSION 0.1.0 LANGUAGES CXX RC)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(QiSettings)
include(QiFlags)
include(QiTargets)
include(QiSymbolDlls)
include(QiFormat)
include(QiResourceIds)

enable_testing()
include(GoogleTest)

# Every test executable's main(): src/workers/testing.
set(QI_TEST_MAIN qi::test_main)

add_subdirectory(third_party)
qi_add_symbol_dlls()
add_subdirectory(src/common)
add_subdirectory(src/native)
add_subdirectory(src/native_shell)
add_subdirectory(src/workers)
add_subdirectory(src/log)
add_subdirectory(src/settings)
add_subdirectory(src/startup)
add_subdirectory(src/pe)
add_subdirectory(src/query)
add_subdirectory(src/paths)
add_subdirectory(src/etw)
add_subdirectory(src/snapshot)
add_subdirectory(src/names)
add_subdirectory(src/enrich)
add_subdirectory(src/history)
add_subdirectory(src/capture)
add_subdirectory(src/services)
add_subdirectory(src/controllers)
add_subdirectory(src/cli)
add_subdirectory(test/support)
add_subdirectory(src/ui_native)
add_subdirectory(src/ui)
add_subdirectory(apps/qi)
add_subdirectory(apps/qinternals)
if(QI_SANITIZE STREQUAL "fuzzer")
  add_subdirectory(fuzz)
endif()

# Configure fails when a core target links a UI library.
qi_check_mvc()

# Configure fails when two string table ids share a number.
qi_check_resource_ids()
