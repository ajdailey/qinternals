# ruleid: no-warning-overrides
target_compile_options(qi_common PRIVATE /wd4995)
# ruleid: no-warning-overrides
target_compile_options(qi_common PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/wd6326>)
# ruleid: no-warning-overrides
add_compile_options(-wd4100)
# ruleid: no-warning-overrides
string(APPEND CMAKE_CXX_FLAGS " /W3")
# ruleid: no-warning-overrides
target_compile_options(qi_common PRIVATE /WX-)
# ruleid: no-warning-overrides
target_compile_options(qi_common PRIVATE /w)
# ruleid: no-warning-overrides
target_compile_options(qi_common PRIVATE "/analyze-")
# ruleid: no-warning-overrides
set_source_files_properties(error.cpp PROPERTIES COMPILE_OPTIONS "/W0")
# ruleid: no-warning-overrides
set_property(SOURCE error.cpp APPEND PROPERTY COMPILE_FLAGS -W1)

# ok: no-warning-overrides
set(QI_CXX_FLAGS /W4 /WX /we4062 /analyze /external:W0 /analyze:external-)
# ok: no-warning-overrides
target_compile_options(qi_common PRIVATE /w14995 /wo4996)
# ok: no-warning-overrides
set(path "${dir}/wd4/W3/w")
# ok: no-warning-overrides
add_compile_options(/Wall)
function(qi_add_test component)
  # ok: no-warning-overrides
  target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/wd6326>)
  # ruleid: no-warning-overrides
  target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/wd6326 /wd4995>)
endfunction()

# ok: no-warning-overrides
set_source_files_properties(src/threads.cpp PROPERTIES COMPILE_OPTIONS /wd6258)
# ruleid: no-warning-overrides
set_source_files_properties(src/workers.cpp PROPERTIES COMPILE_OPTIONS /wd6258)
# ruleid: no-warning-overrides
set_source_files_properties(src/threads.cpp PROPERTIES COMPILE_OPTIONS "/wd6258 /wd6001")
# ruleid: no-warning-overrides
  set_source_files_properties(src/threads.cpp PROPERTIES COMPILE_OPTIONS /wd6258)
