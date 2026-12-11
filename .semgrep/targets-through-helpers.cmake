# ruleid: targets-through-helpers
add_executable(tool main.cpp)
# ruleid: targets-through-helpers
  add_library(helper STATIC helper.cpp)
# ruleid: targets-through-helpers
ADD_LIBRARY(upper STATIC upper.cpp)
# ruleid: targets-through-helpers
Add_Executable(mixed mixed.cpp)
# ruleid: targets-through-helpers
#[[bracket comment]] add_executable(after_comment main.cpp)
# ruleid: targets-through-helpers
if(TRUE) add_library(inline STATIC inline.cpp) endif()
# ruleid: targets-through-helpers
cmake_language(CALL add_library raw STATIC raw.cpp)
# ruleid: targets-through-helpers
cmake_language(EVAL CODE "add_${kind}(evaluated main.cpp)")

# ok: targets-through-helpers
qi_add_executable(qi CORE main.cpp qi.rc)
# ok: targets-through-helpers
qi_add_core_library(common src/error.cpp)
# ok: targets-through-helpers
cmake_language(GET_MESSAGE_LOG_LEVEL level)
# ok: targets-through-helpers
# A comment may name add_executable( and cmake_language(CALL.
# ok: targets-through-helpers
set(name planted)  # a trailing comment may name add_library(.
