# The symbol DLLs (dbghelp.dll, symsrv.dll, msdia140.dll) and license terms, copied beside the
# executables. The DLLs come from the cache scripts/fetch-symbol-dlls.ps1 fills;
# third_party/symbol_dlls/pins.txt pins them all.

set(QI_SYMBOL_DLL_SOURCE "${CMAKE_CURRENT_LIST_DIR}/../third_party/symbol_dlls")
set(QI_SYMBOL_DLL_CACHE "${CMAKE_CURRENT_LIST_DIR}/../build/symbol-dlls")
cmake_path(NORMAL_PATH QI_SYMBOL_DLL_SOURCE)
cmake_path(NORMAL_PATH QI_SYMBOL_DLL_CACHE)

# Fails configure unless <path> is there with <sha256>.
function(_qi_check_symbol_file path sha256)
  set(hint "Run scripts\\fetch-symbol-dlls.ps1, then configure again.")
  if(NOT EXISTS "${path}")
    message(FATAL_ERROR "${path} is missing. ${hint}")
  endif()
  file(SHA256 "${path}" actual)
  if(NOT actual STREQUAL sha256)
    message(FATAL_ERROR "${path} has SHA-256 ${actual}, not ${sha256}. ${hint}")
  endif()
endfunction()

# qi_add_symbol_dlls()
# The target symbol_dlls: this architecture's DLLs and the license terms copied to the
# executables' directory. The fuzz build builds no program and needs none of them.
function(qi_add_symbol_dlls)
  if(QI_SANITIZE STREQUAL "fuzzer")
    return()
  endif()
  set(pins "${QI_SYMBOL_DLL_SOURCE}/pins.txt")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pins}")
  file(STRINGS "${pins}" files REGEX "^file ${QI_ARCH} ")
  file(STRINGS "${pins}" license REGEX "^license ")
  if(NOT files OR NOT license)
    message(FATAL_ERROR "${pins} pins no ${QI_ARCH} file or no license.")
  endif()
  set(sources "")
  foreach(line IN LISTS files)
    separate_arguments(fields UNIX_COMMAND "${line}")
    list(GET fields 2 name)
    list(GET fields 5 sha256)
    _qi_check_symbol_file("${QI_SYMBOL_DLL_CACHE}/${QI_ARCH}/${name}" "${sha256}")
    list(APPEND sources "${QI_SYMBOL_DLL_CACHE}/${QI_ARCH}/${name}")
  endforeach()
  separate_arguments(fields UNIX_COMMAND "${license}")
  list(GET fields 1 name)
  list(GET fields 2 sha256)
  _qi_check_symbol_file("${QI_SYMBOL_DLL_SOURCE}/${name}" "${sha256}")
  list(APPEND sources "${QI_SYMBOL_DLL_SOURCE}/${name}")
  # The hash is in the command line, so another file is copied whatever its date: a DLL keeps its
  # package's, which can be older than the copy.
  set(copies "")
  foreach(source IN LISTS sources)
    get_filename_component(name "${source}" NAME)
    file(SHA256 "${source}" sha256)
    set(copy "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${name}")
    add_custom_command(OUTPUT "${copy}"
                       COMMAND "${CMAKE_COMMAND}" -E env "QI_PIN=${sha256}" "${CMAKE_COMMAND}" -E copy
                               "${source}" "${copy}"
                       DEPENDS "${source}" VERBATIM)
    list(APPEND copies "${copy}")
  endforeach()
  add_custom_target(symbol_dlls DEPENDS ${copies})
endfunction()

# qi_use_symbol_dlls(<target>...)
# The executables that load the DLLs from their own folder.
function(qi_use_symbol_dlls)
  if(QI_SANITIZE STREQUAL "fuzzer")
    return()
  endif()
  foreach(target IN LISTS ARGN)
    add_dependencies(${target} symbol_dlls)
  endforeach()
endfunction()

# qi_write_symbol_dll_pins(<header.in> <header>)
# Writes the header with this architecture's pinned hash of each DLL, QI_PIN_<name without .dll>.
function(qi_write_symbol_dll_pins template header)
  set(pins "${QI_SYMBOL_DLL_SOURCE}/pins.txt")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pins}")
  foreach(name dbghelp symsrv msdia140)
    file(STRINGS "${pins}" line REGEX "^file ${QI_ARCH} ${name}\\.dll ")
    if(NOT line MATCHES " ([0-9a-f]+)$")
      message(FATAL_ERROR "${pins} pins no ${QI_ARCH} ${name}.dll.")
    endif()
    set(QI_PIN_${name} "${CMAKE_MATCH_1}")
  endforeach()
  configure_file("${template}" "${header}" @ONLY)
endfunction()
