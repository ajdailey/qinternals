# Compiler, runtime and architecture settings shared by the product build (CMakeLists.txt) and
# the planted-violation project (test/planted). Included after project().

# MSVC cl only. clang-cl also sets MSVC, but it ignores #pragma deprecated, so the UI-thread bans
# (qi/ui_thread_bans.h) would compile out.
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  message(FATAL_ERROR "QInternals builds with MSVC cl only, not ${CMAKE_CXX_COMPILER_ID} "
                      "(${CMAKE_CXX_COMPILER}).")
endif()

# CMake maps C++23 to /std:c++latest for MSVC; cl 19.52 accepts /std:c++23.
set(CMAKE_CXX23_STANDARD_COMPILE_OPTION "/std:c++23")
set(CMAKE_CXX23_EXTENSION_COMPILE_OPTION "/std:c++23")
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# No C++ modules in this repository: no module scanning, so no @<object>.modmap response files
# in the compile commands (clang-tidy cannot read them).
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# kernel32 only on every link line: CMake's default list adds user32, gdi32 and comdlg32, which
# the MVC import check would then see only when a core target calls them. A target names any
# other library it needs.
set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib")

# Static C++ runtime on every target, third-party included.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# PDBs in every configuration, Release included.
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT ProgramDatabase)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")

# Target architecture from the compiler: the developer environment selects it.
string(TOLOWER "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}" QI_ARCH)
if(NOT QI_ARCH MATCHES "^(x64|arm64)$")
  message(FATAL_ERROR "Unsupported target architecture '${QI_ARCH}': x64 and arm64 only.")
endif()
set(QI_EXPECTED_ARCH "" CACHE STRING "Architecture the preset targets; empty skips the check")
if(QI_EXPECTED_ARCH AND NOT QI_EXPECTED_ARCH STREQUAL QI_ARCH)
  message(FATAL_ERROR "Preset targets ${QI_EXPECTED_ARCH} but the compiler targets ${QI_ARCH}: "
                      "enter the ${QI_EXPECTED_ARCH} developer environment.")
endif()

set(QI_SANITIZE "" CACHE STRING "Sanitizer build: empty, address or fuzzer")
set_property(CACHE QI_SANITIZE PROPERTY STRINGS "" address fuzzer)
if(QI_SANITIZE STREQUAL "address" OR QI_SANITIZE STREQUAL "fuzzer")
  # Every target, third-party included: the STL's annotation checks fail the link when only
  # some objects are instrumented. /RTC is incompatible with /fsanitize=address.
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/fsanitize=address>")
  string(REGEX REPLACE "[/-]RTC[1csu]*" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
elseif(NOT QI_SANITIZE STREQUAL "")
  message(FATAL_ERROR "QI_SANITIZE must be empty, address or fuzzer, not '${QI_SANITIZE}'.")
endif()

# Builds link the Spectre-mitigated runtime libraries, which LIB lists only in a developer
# environment entered with -vcvars_spectre_libs=spectre. That directory has no sanitizer
# runtimes, so the address and fuzzer builds use the standard environment and skip the check.
if(QI_SANITIZE STREQUAL "")
  string(TOLOWER "$ENV{LIB}" qi_lib_path)
  string(REPLACE "\\" "/" qi_lib_path "${qi_lib_path}")
  if(NOT qi_lib_path MATCHES "/lib/spectre/${QI_ARCH}/?(;|$)")
    set(qi_vcvars_arch amd64)
    if(QI_ARCH STREQUAL "arm64")
      set(qi_vcvars_arch amd64_arm64)
    endif()
    message(FATAL_ERROR "LIB has no lib\\spectre\\${QI_ARCH} directory. Install the "
                        "Spectre-mitigated libraries and enter the developer environment with "
                        "vcvarsall.bat ${qi_vcvars_arch} -vcvars_spectre_libs=spectre.")
  endif()
endif()
