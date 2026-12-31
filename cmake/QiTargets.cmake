# Target helpers. Every QInternals target is created through one of these so it gets the
# flags in QiFlags.cmake and depends on the format target (QiFormat.cmake). The Semgrep rule
# targets-through-helpers fails a raw add_library or add_executable elsewhere.

set(QI_UI_THREAD_BANS "${CMAKE_CURRENT_LIST_DIR}/../src/ui_thread_bans/include/qi/ui_thread_bans.h")
cmake_path(NORMAL_PATH QI_UI_THREAD_BANS)

# Libraries and DLLs a core target must not reach, by file name without extension.
set(QI_MVC_BANNED_LIBRARIES user32 gdi32 comctl32 uxtheme dwmapi comdlg32 win32u gdiplus d2d1
                            dwrite)

# The C++ source extensions (cpp_extensions.txt), which format, clang-tidy and Semgrep cover.
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/cpp_extensions.txt" QI_CPP_EXTENSIONS REGEX "^\\.")

# Fails configure on a source the checks do not cover. A helper takes the extensions in
# QI_CPP_EXTENSIONS except .ixx (QInternals has no C++ modules, and Semgrep does not parse .ixx
# as C++), and .rc, compared case-sensitively: the Semgrep include globs and the gate's source
# lists match the lowercase forms only.
function(_qi_check_sources target)
  set(allowed ${QI_CPP_EXTENSIONS} .rc)
  list(REMOVE_ITEM allowed .ixx)
  foreach(source IN LISTS ARGN)
    get_filename_component(extension "${source}" LAST_EXT)
    if(NOT extension IN_LIST allowed)
      message(FATAL_ERROR "${source}: not a C++ source extension the checks cover "
                          "(cmake/cpp_extensions.txt, except .ixx) or .rc; target ${target}.")
    endif()
  endforeach()
endfunction()

# Shared by the library helpers: a static library qi_<name> (alias qi::<name>) with public
# headers in include/ beside the calling CMakeLists.txt.
function(_qi_add_library name)
  _qi_check_sources(qi_${name} ${ARGN})
  add_library(qi_${name} STATIC ${ARGN})
  add_library(qi::${name} ALIAS qi_${name})
  target_include_directories(qi_${name} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  qi_apply_compile_flags(qi_${name})
  add_dependencies(qi_${name} format)
  if(QI_SANITIZE STREQUAL "fuzzer")
    target_compile_options(qi_${name}
                           PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${QI_FUZZ_COVERAGE_FLAGS}>")
  endif()
endfunction()

# Force-includes qi/ui_thread_bans.h into the target's C++ sources: a blocking Win32 call there
# is warning C4995, an error under /WX.
function(qi_apply_ui_thread_bans target)
  target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/FI${QI_UI_THREAD_BANS}>")
endfunction()

# qi_add_core_library(<name> <sources>...)
# A model or console library: compiled with NOUSER, NOGDI and NOMENUS.
function(qi_add_core_library name)
  _qi_add_library(${name} ${ARGN})
  qi_apply_core_definitions(qi_${name})
  set_target_properties(qi_${name} PROPERTIES QI_CORE TRUE)
endfunction()

# qi_add_model_library(<name>)
# Value types a controller may include: an INTERFACE library qi_<name> (alias qi::<name>), core,
# with the headers in model/include/ beside the calling CMakeLists.txt and no sources. A component
# links its model PUBLIC; services links it PUBLIC and the component PRIVATE, so a controller
# includes the values but not the component's calls.
function(qi_add_model_library name)
  add_library(qi_${name} INTERFACE)
  add_library(qi::${name} ALIAS qi_${name})
  target_include_directories(qi_${name} INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/model/include")
  set_target_properties(qi_${name} PROPERTIES QI_CORE TRUE)
endfunction()

# qi_add_controller_library(<name> <sources>...)
# A controllers library: core, and its sources run on the UI thread, so the UI-thread bans apply.
function(qi_add_controller_library name)
  qi_add_core_library(${name} ${ARGN})
  qi_apply_ui_thread_bans(qi_${name})
endfunction()

# qi_add_ui_library(<name> <sources>...)
# A Win32 view library: the UI declarations stay available and the UI-thread bans apply.
function(qi_add_ui_library name)
  _qi_add_library(${name} ${ARGN})
  qi_apply_ui_thread_bans(qi_${name})
  set_target_properties(qi_${name} PROPERTIES QI_UI TRUE)
endfunction()

# qi_add_ui_native_library(<name> <sources>...)
# The ui native-access library: undocumented UI interfaces resolved at run time. A UI library
# without the UI-thread bans (its probe loads a module on a worker); qi_check_mvc fails a link to
# it from any target qi_allow_ui_native has not named, its own tests excepted.
function(qi_add_ui_native_library name)
  _qi_add_library(${name} ${ARGN})
  set_target_properties(qi_${name} PROPERTIES QI_UI TRUE QI_UI_NATIVE TRUE)
endfunction()

# qi_allow_ui_native(<target>)
# Lets <target> link a ui native-access library: the ui library only.
function(qi_allow_ui_native target)
  set_target_properties(${target} PROPERTIES QI_UI_NATIVE_ALLOWED TRUE)
endfunction()

# qi_add_native_shell_library(<name> <sources>...)
# The core library of the COM and shell calls: core for every check, but compiled without NOUSER,
# NOGDI and NOMENUS, which their headers do not allow. qi_check_mvc fails a link to it from any
# target qi_allow_native_shell has not named, its own tests excepted.
function(qi_add_native_shell_library name)
  _qi_add_library(${name} ${ARGN})
  set_target_properties(qi_${name} PROPERTIES QI_CORE TRUE QI_NATIVE_SHELL TRUE)
endfunction()

# qi_allow_native_shell(<target>)
# Lets <target>, a core target that uses COM or the shell, link that library.
function(qi_allow_native_shell target)
  set_target_properties(${target} PROPERTIES QI_NATIVE_SHELL_ALLOWED TRUE)
endfunction()

# qi_add_executable(<name> [WIN32] [CORE] <sources>...)
# WIN32 builds a GUI-subsystem program. CORE compiles it with NOUSER, NOGDI and NOMENUS. The
# manifest is embedded by the program's .rc, so the linker writes none. The fuzz build leaves
# programs out of the default target: its instrumented libraries link only into fuzz targets.
function(qi_add_executable name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "WIN32;CORE" "" "")
  _qi_check_sources(${name} ${arg_UNPARSED_ARGUMENTS})
  if(arg_WIN32)
    add_executable(${name} WIN32 ${arg_UNPARSED_ARGUMENTS})
  else()
    add_executable(${name} ${arg_UNPARSED_ARGUMENTS})
  endif()
  qi_apply_compile_flags(${name})
  qi_apply_link_flags(${name})
  add_dependencies(${name} format)
  target_link_options(${name} PRIVATE /MANIFEST:NO)
  # Static imports resolve from System32 only. A sanitizer build imports its runtime from PATH.
  if(QI_SANITIZE STREQUAL "")
    target_link_options(${name} PRIVATE /DEPENDENTLOADFLAG:0x800)
  endif()
  if(arg_CORE)
    qi_apply_core_definitions(${name})
    set_target_properties(${name} PROPERTIES QI_CORE TRUE)
  endif()
  if(QI_SANITIZE STREQUAL "fuzzer")
    set_target_properties(${name} PROPERTIES EXCLUDE_FROM_ALL TRUE)
  endif()
endfunction()

# qi_add_test(<component> [LANE <lane>] <sources>...)
# The GoogleTest executable qi_<component>_test for library qi::<component>. With LANE, the
# executable is qi_<component>_<lane>_test (hyphens as underscores) and its tests carry the ctest
# label <lane>: admin (needs an elevated token; the default test presets leave it out),
# native-access (per-build tests of undocumented interfaces and layout tables), gui (windows on
# an interactive desktop; the default test presets leave it out) or online (needs the Internet; the
# default test presets leave it out). A core library's tests are core
# too; a ui native-access library's tests may link it. main() comes from QI_TEST_MAIN when it is set (the product build sets
# qi::test_main, GoogleTest with the hang watchdog), otherwise from GoogleTest. Tests are listed
# when ctest runs, so a cross build never runs one. The fuzz build defines the target but neither
# builds nor registers it.
function(qi_add_test component)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "LANE" "")
  set(target qi_${component}_test)
  if(DEFINED arg_LANE)
    if(NOT arg_LANE MATCHES "^(admin|native-access|gui|online)$")
      message(FATAL_ERROR "qi_add_test(${component}): LANE is admin, native-access, gui or online, "
                          "not '${arg_LANE}'.")
    endif()
    string(REPLACE "-" "_" lane_id "${arg_LANE}")
    set(target qi_${component}_${lane_id}_test)
  endif()
  _qi_check_sources(${target} ${arg_UNPARSED_ARGUMENTS})
  add_executable(${target} ${arg_UNPARSED_ARGUMENTS})
  if(DEFINED QI_TEST_MAIN)
    target_link_libraries(${target} PRIVATE qi::${component} ${QI_TEST_MAIN})
  else()
    target_link_libraries(${target} PRIVATE qi::${component} GTest::gtest_main)
  endif()
  qi_apply_compile_flags(${target})
  qi_apply_link_flags(${target})
  # GoogleTest's assertion macros expand `switch (0) case 0:` under MSVC, which /analyze reports
  # as C6326 on every assertion. Test executables only; rule no-warning-overrides allows this
  # exact line and no other.
  target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/wd6326>)
  add_dependencies(${target} format)
  get_target_property(core qi_${component} QI_CORE)
  if(core)
    qi_apply_core_definitions(${target})
    set_target_properties(${target} PROPERTIES QI_CORE TRUE)
  endif()
  get_target_property(ui_native qi_${component} QI_UI_NATIVE)
  if(ui_native)
    qi_allow_ui_native(${target})
  endif()
  get_target_property(native_shell qi_${component} QI_NATIVE_SHELL)
  if(native_shell)
    qi_allow_native_shell(${target})
  endif()
  if(QI_SANITIZE STREQUAL "fuzzer")
    set_target_properties(${target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    return()
  endif()
  if(DEFINED arg_LANE)
    gtest_discover_tests(${target} DISCOVERY_MODE PRE_TEST PROPERTIES LABELS ${arg_LANE})
  else()
    gtest_discover_tests(${target} DISCOVERY_MODE PRE_TEST)
  endif()
endfunction()

# qi_add_test_dll(<name> <source> [BASE <address>])
# A DLL the module tests load, <name>.dll beside the test executables. It takes none of the
# QInternals compile options (the sanitizer included): it exports one function and calls nothing.
# BASE links it at that preferred base without /DYNAMICBASE, so the loader moves it only when that
# range is taken (a forced relocation); x64 only, since the ARM64 linker requires /DYNAMICBASE.
function(qi_add_test_dll name source)
  cmake_parse_arguments(PARSE_ARGV 2 arg "" "BASE" "")
  _qi_check_sources(${name} ${source})
  add_library(${name} SHARED ${source})
  set_property(TARGET ${name} PROPERTY COMPILE_OPTIONS "")
  target_compile_options(${name} PRIVATE /W4 /WX)
  if(DEFINED arg_BASE)
    target_link_options(${name} PRIVATE /BASE:${arg_BASE} /DYNAMICBASE:NO /HIGHENTROPYVA:NO)
  endif()
  add_dependencies(${name} format)
endfunction()

# qi_add_fuzz_target(<name> <sources>...)
# The libFuzzer executable qi_fuzz_<name>, built by the fuzz presets only. It defines
# LLVMFuzzerTestOneInput; libFuzzer supplies main. Link the library under test with
# target_link_libraries(qi_fuzz_<name> PRIVATE qi::<component>). The ctest entry runs 100 inputs
# as a smoke test; scripts/gate.ps1 runs each target for 60 s.
function(qi_add_fuzz_target name)
  if(NOT QI_SANITIZE STREQUAL "fuzzer")
    message(FATAL_ERROR "qi_add_fuzz_target(${name}) needs QI_SANITIZE=fuzzer (a fuzz preset).")
  endif()
  set(target qi_fuzz_${name})
  _qi_check_sources(${target} ${ARGN})
  add_executable(${target} ${ARGN})
  qi_apply_compile_flags(${target})
  qi_apply_core_definitions(${target})
  target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/fsanitize=fuzzer>")
  qi_apply_link_flags(${target})
  add_dependencies(${target} format)
  add_test(NAME ${target} COMMAND ${target} -runs=100)
endfunction()

# Every target defined in <dir> and its subdirectories.
function(_qi_targets_in dir out)
  get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
  get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
  foreach(subdir IN LISTS subdirs)
    _qi_targets_in("${subdir}" sub_targets)
    list(APPEND targets ${sub_targets})
  endforeach()
  set(${out} ${targets} PARENT_SCOPE)
endfunction()

# The target an item names, alias resolved; empty when the item is not a target.
function(_qi_resolve_target item out)
  set(resolved "")
  if(TARGET "${item}")
    get_target_property(aliased "${item}" ALIASED_TARGET)
    if(aliased)
      set(resolved "${aliased}")
    else()
      set(resolved "${item}")
    endif()
  endif()
  set(${out} "${resolved}" PARENT_SCOPE)
endfunction()

# Appends to <out> one "<root> -> ... -> <banned>" line for each UI library or banned system
# library <root> reaches through LINK_LIBRARIES and INTERFACE_LINK_LIBRARIES. Generator
# expressions are split into their names, so a conditional link counts as a link.
function(_qi_mvc_violations root out)
  set(lines "")
  set(queue "${root}")
  set(seen "${root}")
  set(_qi_via_${root} "")
  while(queue)
    list(POP_FRONT queue current)
    set(items "")
    foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
      get_target_property(value "${current}" ${property})
      if(value)
        list(APPEND items ${value})
      endif()
    endforeach()
    foreach(item IN LISTS items)
      # Every single ":" and the generator-expression syntax separate names; "::" stays.
      string(REPLACE "::" "_QI_SCOPE_" text "${item}")
      string(REGEX REPLACE "[$<>,:]" " " text "${text}")
      string(REPLACE "_QI_SCOPE_" "::" text "${text}")
      string(REGEX REPLACE "[ \t]+" ";" tokens "${text}")
      foreach(token IN LISTS tokens)
        if(token STREQUAL "")
          continue()
        endif()
        _qi_resolve_target("${token}" dependency)
        if(dependency)
          if(NOT dependency IN_LIST seen)
            list(APPEND seen "${dependency}")
            list(APPEND queue "${dependency}")
            set(_qi_via_${dependency} "${current}")
          endif()
          get_target_property(ui "${dependency}" QI_UI)
          if(NOT ui)
            continue()
          endif()
          set(banned "${dependency}")
        else()
          get_filename_component(banned "${token}" NAME_WE)
          string(TOLOWER "${banned}" banned)
          string(REGEX REPLACE "^-l" "" banned "${banned}")
          if(NOT banned IN_LIST QI_MVC_BANNED_LIBRARIES)
            continue()
          endif()
        endif()
        set(chain "${banned}")
        set(step "${current}")
        while(NOT step STREQUAL "")
          set(chain "${step} -> ${chain}")
          set(step "${_qi_via_${step}}")
        endwhile()
        list(APPEND lines "${chain}")
      endforeach()
    endforeach()
  endwhile()
  list(REMOVE_DUPLICATES lines)
  set(${out} ${lines} PARENT_SCOPE)
endfunction()

# Appends to <out> one "<target> -> <library>" line for each library with property <kind>
# (QI_UI_NATIVE or QI_NATIVE_SHELL) that <target> links directly without <kind>_ALLOWED.
function(_qi_named_link_violations target kind out)
  set(lines "")
  get_target_property(allowed "${target}" ${kind}_ALLOWED)
  get_target_property(type "${target}" TYPE)
  if(NOT allowed AND NOT type STREQUAL "UTILITY")
    foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
      get_target_property(value "${target}" ${property})
      if(NOT value)
        continue()
      endif()
      foreach(item IN LISTS value)
        string(REPLACE "::" "_QI_SCOPE_" text "${item}")
        string(REGEX REPLACE "[$<>,:]" " " text "${text}")
        string(REPLACE "_QI_SCOPE_" "::" text "${text}")
        string(REGEX REPLACE "[ \t]+" ";" tokens "${text}")
        foreach(token IN LISTS tokens)
          _qi_resolve_target("${token}" dependency)
          if(dependency)
            get_target_property(native "${dependency}" ${kind})
            if(native)
              list(APPEND lines "${target} -> ${dependency}")
            endif()
          endif()
        endforeach()
      endforeach()
    endforeach()
  endif()
  list(REMOVE_DUPLICATES lines)
  set(${out} ${lines} PARENT_SCOPE)
endfunction()

# qi_check_mvc()
# Called once after every target is defined. Configure fails when a core target (QI_CORE)
# reaches a UI library (QI_UI) or one of QI_MVC_BANNED_LIBRARIES, and when a target links a ui
# native-access library or the native_shell library without being named for it. Writes
# qi_core_executables.txt in the build directory: the path of every core executable, one per
# line, which scripts/check-mvc.ps1 checks for banned imports.
function(qi_check_mvc)
  _qi_targets_in("${CMAKE_SOURCE_DIR}" targets)
  set(violations "")
  set(executables "")
  set(native_links "")
  set(shell_links "")
  foreach(target IN LISTS targets)
    _qi_named_link_violations("${target}" QI_UI_NATIVE lines)
    list(APPEND native_links ${lines})
    _qi_named_link_violations("${target}" QI_NATIVE_SHELL lines)
    list(APPEND shell_links ${lines})
    get_target_property(core "${target}" QI_CORE)
    if(NOT core)
      continue()
    endif()
    _qi_mvc_violations("${target}" lines)
    list(APPEND violations ${lines})
    get_target_property(type "${target}" TYPE)
    get_target_property(excluded "${target}" EXCLUDE_FROM_ALL)
    if(type STREQUAL "EXECUTABLE" AND NOT excluded)
      string(APPEND executables "$<TARGET_FILE:${target}>\n")
    endif()
  endforeach()
  if(violations)
    list(JOIN violations "\n  " text)
    message(FATAL_ERROR "qi_check_mvc: core targets reach UI libraries:\n  ${text}")
  endif()
  if(native_links)
    list(JOIN native_links "\n  " text)
    message(FATAL_ERROR "qi_check_mvc: only the ui library links a ui native-access library "
                        "(qi_allow_ui_native):\n  ${text}")
  endif()
  if(shell_links)
    list(JOIN shell_links "\n  " text)
    message(FATAL_ERROR "qi_check_mvc: only a named core target links native_shell "
                        "(qi_allow_native_shell):\n  ${text}")
  endif()
  file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/qi_core_executables.txt" CONTENT "${executables}")
endfunction()
