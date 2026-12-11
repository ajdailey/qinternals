# Compiler and linker flags for QInternals targets. Third-party targets keep their own flags;
# their headers are external, so /W4 /WX /analyze judge only QInternals code.

# /we4062: a switch over an enum without a default must handle every enumerator.
set(QI_CXX_FLAGS
    /W4 /WX /we4062 /permissive- /analyze /EHsc /guard:cf /Qspectre /sdl /utf-8 /Zc:__cplusplus
    /external:anglebrackets /external:W0 /analyze:external-)

set(QI_LINK_FLAGS /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /guard:cf /Brepro /INCREMENTAL:NO)
if(QI_ARCH STREQUAL "x64")
  list(APPEND QI_LINK_FLAGS /CETCOMPAT)
endif()

# Release keeps PDBs; /DEBUG turns reference and identical-COMDAT folding off unless named.
# Release compiles with link-time code generation: /GL objects, /LTCG for executables and static
# libraries. Sanitizer builds are Debug and leave it out.
set(QI_RELEASE_LINK_FLAGS /DEBUG /OPT:REF /OPT:ICF)
set(QI_LTCG OFF)
if(QI_SANITIZE STREQUAL "")
  set(QI_LTCG ON)
  list(APPEND QI_RELEASE_LINK_FLAGS /LTCG)
endif()

# SourceLink: every PDB maps the repository root to the sources on GitHub at the commit HEAD names
# at configure time. -DQI_SOURCE_COMMIT=<sha> supplies the commit for a tree without .git.
# Configure warns, and never fails, when the tree has uncommitted changes (the PDBs then name
# sources that differ from the build), or when the root is not the top of a git checkout: with no
# override, the PDBs then carry no SourceLink rather than another repository's commit, and the
# gate's BinSkim step fails (BA2027).
set(QI_SOURCE_COMMIT "" CACHE STRING "Commit the SourceLink URLs name; empty reads git HEAD")
get_filename_component(qi_repo_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(qi_commit "${QI_SOURCE_COMMIT}")
set(qi_no_commit_reason "QI_SOURCE_COMMIT is '${qi_commit}', not a 40-digit commit")
if(qi_commit STREQUAL "")
  set(qi_no_commit_reason "git not found")
  find_package(Git QUIET)
endif()
# Runs git in the repository root; output in <out>, empty on failure.
function(_qi_git out)
  execute_process(COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${qi_repo_root}"
                          -C "${qi_repo_root}" ${ARGN}
                  OUTPUT_VARIABLE text OUTPUT_STRIP_TRAILING_WHITESPACE
                  RESULT_VARIABLE result ERROR_QUIET)
  if(NOT result EQUAL 0)
    set(text "")
  endif()
  set(${out} "${text}" PARENT_SCOPE)
endfunction()
if(qi_commit STREQUAL "" AND GIT_FOUND)
  # git -C walks up to an enclosing repository when the root has no .git of its own.
  _qi_git(qi_git_top rev-parse --show-toplevel)
  set(qi_root_compare "${qi_repo_root}")
  if(qi_git_top)
    file(REAL_PATH "${qi_git_top}" qi_git_top)
  endif()
  file(REAL_PATH "${qi_root_compare}" qi_root_compare)
  if(CMAKE_HOST_WIN32)
    string(TOLOWER "${qi_git_top}" qi_git_top)
    string(TOLOWER "${qi_root_compare}" qi_root_compare)
  endif()
  if(qi_git_top STREQUAL "")
    set(qi_no_commit_reason "${qi_repo_root} is not in a git checkout")
  elseif(NOT qi_git_top STREQUAL qi_root_compare)
    set(qi_no_commit_reason "the enclosing git checkout is ${qi_git_top}, not ${qi_repo_root}")
  else()
    set(qi_no_commit_reason "git rev-parse HEAD names no commit")
    _qi_git(qi_commit rev-parse HEAD)
    _qi_git(qi_git_status status --porcelain)
    if(NOT qi_git_status STREQUAL "")
      message(WARNING "SourceLink names commit ${qi_commit}, but ${qi_repo_root} has uncommitted "
                      "changes: the PDBs link to sources that differ from this build.")
    endif()
  endif()
endif()
string(LENGTH "${qi_commit}" qi_commit_length)
if(qi_commit MATCHES "^[0-9a-f]+$" AND qi_commit_length EQUAL 40)
  file(TO_NATIVE_PATH "${qi_repo_root}/*" qi_sourcelink_root)
  string(REPLACE "\\" "\\\\" qi_sourcelink_root "${qi_sourcelink_root}")
  set(QI_SOURCELINK_JSON "${CMAKE_BINARY_DIR}/sourcelink.json")
  file(WRITE "${QI_SOURCELINK_JSON}"
       "{\"documents\":{\"${qi_sourcelink_root}\":"
       "\"https://raw.githubusercontent.com/ajdailey/qinternals/${qi_commit}/*\"}}\n")
  list(APPEND QI_LINK_FLAGS "/SOURCELINK:${QI_SOURCELINK_JSON}")
else()
  message(WARNING "No SourceLink: ${qi_no_commit_reason}. BinSkim reports BA2027.")
endif()

# libFuzzer coverage instrumentation for the libraries under test; a fuzz target adds
# /fsanitize=fuzzer itself.
set(QI_FUZZ_COVERAGE_FLAGS
    /fsanitize-coverage=inline-8bit-counters /fsanitize-coverage=edge
    /fsanitize-coverage=trace-cmp /fsanitize-coverage=trace-div)

# Applies the compile flags and common definitions to a QInternals target. The flags are
# C++-only: rc.exe rejects them.
function(qi_apply_compile_flags target)
  target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${QI_CXX_FLAGS}>")
  target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  if(QI_LTCG)
    target_compile_options(${target}
                           PRIVATE "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/GL>")
    set_property(TARGET ${target} APPEND
                 PROPERTY STATIC_LIBRARY_OPTIONS "$<$<CONFIG:Release>:/LTCG>")
  endif()
endfunction()

# Applies the linker flags to a QInternals executable.
function(qi_apply_link_flags target)
  target_link_options(${target} PRIVATE ${QI_LINK_FLAGS}
                      "$<$<CONFIG:Release>:${QI_RELEASE_LINK_FLAGS}>")
endfunction()

# Removes the UI declarations from a core target's C++ sources: a UI call fails to compile.
# wil/resource.h declares its window and cursor owners once winuser.h has defined _WINUSER_,
# which winuser.h does under NOUSER too. __WIL__WINUSER_, that block's guard, skips it;
# RESOURCE_SUPPRESS_STL drops WIL's shared_any owners, which name the window owners.
function(qi_apply_core_definitions target)
  set(definitions NOUSER NOGDI NOMENUS __WIL__WINUSER_ RESOURCE_SUPPRESS_STL)
  target_compile_definitions(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${definitions}>")
endfunction()
