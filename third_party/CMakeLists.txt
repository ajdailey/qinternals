# Vendored dependencies at pinned releases; versions and archive hashes are in VERSIONS.txt.

# GoogleTest links the static runtime set by CMAKE_MSVC_RUNTIME_LIBRARY and installs nothing.
set(gtest_force_shared_crt OFF)
set(INSTALL_GTEST OFF)
add_subdirectory(googletest EXCLUDE_FROM_ALL)

# WIL is header-only. SYSTEM makes its headers external to /W4 /WX /analyze.
add_library(qi_wil INTERFACE)
add_library(qi::wil ALIAS qi_wil)
target_include_directories(qi_wil SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/wil/include")

# SYSTEM: GoogleTest's headers are external to the warnings, /analyze and clang-tidy of the tests
# that include them.
set_target_properties(gtest gtest_main gmock gmock_main PROPERTIES SYSTEM TRUE)
