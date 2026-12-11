cmake_minimum_required(VERSION 3.28)

# Run by the format target as `cmake -P` with CLANG_FORMAT and SOURCE_DIR set: clang-format -i
# over every C++ source (cmake/cpp_extensions.txt) under src, apps, test and fuzz. The sources
# are listed at build time, so a new file needs no reconfigure. clang-format rewrites only files
# it changes.

file(STRINGS "${SOURCE_DIR}/cmake/cpp_extensions.txt" extensions REGEX "^\\.")
set(globs "")
foreach(dir IN ITEMS src apps test fuzz)
  foreach(extension IN LISTS extensions)
    list(APPEND globs "${SOURCE_DIR}/${dir}/*${extension}")
  endforeach()
endforeach()
file(GLOB_RECURSE sources ${globs})
# Fixtures are byte-exact.
list(FILTER sources EXCLUDE REGEX "/test/fixtures/")

# Batches of 50 files keep each command line within the Windows limit.
function(qi_format_batch)
  execute_process(COMMAND "${CLANG_FORMAT}" -i --style=file ${ARGN}
                  WORKING_DIRECTORY "${SOURCE_DIR}" RESULT_VARIABLE result)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "clang-format -i failed: ${result}")
  endif()
endfunction()

set(batch "")
foreach(source IN LISTS sources)
  list(APPEND batch "${source}")
  list(LENGTH batch size)
  if(size EQUAL 50)
    qi_format_batch(${batch})
    set(batch "")
  endif()
endforeach()
if(NOT batch STREQUAL "")
  qi_format_batch(${batch})
endif()
