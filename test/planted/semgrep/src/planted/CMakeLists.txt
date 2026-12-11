# Planted: targets made without the helpers in cmake/QiTargets.cmake, directly and through
# cmake_language, which targets-through-helpers reports, and a warning turned off for a target,
# which no-warning-overrides reports.
add_executable(planted_raw planted_raw.cpp)
cmake_language(CALL add_library planted_called STATIC planted_raw.cpp)
target_compile_options(planted_raw PRIVATE /wd4995)
