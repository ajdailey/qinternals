# The format target: clang-format -i over every C++ source under src, apps, test and fuzz. Every
# QInternals target depends on it, so a build formats the sources before compiling them.
# Configure fails unless clang-format is 22.1.3: another version formats the tree differently.
# -DQI_CLANG_FORMAT=<path> selects the executable.

set(QI_CLANG_FORMAT_VERSION 22.1.3)
file(TO_CMAKE_PATH "$ENV{VCINSTALLDIR}" qi_vc_dir)
find_program(QI_CLANG_FORMAT clang-format PATHS "${qi_vc_dir}/Tools/Llvm/x64/bin"
             DOC "clang-format ${QI_CLANG_FORMAT_VERSION}")
if(NOT QI_CLANG_FORMAT)
  message(FATAL_ERROR "clang-format not found: install clang-format ${QI_CLANG_FORMAT_VERSION} "
                      "or pass -DQI_CLANG_FORMAT=<path>.")
endif()
execute_process(COMMAND "${QI_CLANG_FORMAT}" --version OUTPUT_VARIABLE qi_version_text)
string(REGEX MATCH "version [0-9]+\\.[0-9]+\\.[0-9]+" qi_version_match "${qi_version_text}")
string(REPLACE "version " "" qi_found_version "${qi_version_match}")
if(NOT qi_found_version STREQUAL QI_CLANG_FORMAT_VERSION)
  message(FATAL_ERROR "${QI_CLANG_FORMAT} is clang-format '${qi_found_version}'; "
                      "${QI_CLANG_FORMAT_VERSION} is required (-DQI_CLANG_FORMAT=<path>).")
endif()

add_custom_target(format
  COMMAND "${CMAKE_COMMAND}" "-DCLANG_FORMAT=${QI_CLANG_FORMAT}"
          "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" -P "${CMAKE_CURRENT_LIST_DIR}/QiFormatRun.cmake"
  COMMENT "clang-format -i"
  VERBATIM)
