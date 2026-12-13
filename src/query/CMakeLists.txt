# The pattern limits and refusals (regex_error.h) are a model library of their own.
qi_add_model_library(query_model)

qi_add_core_library(query src/regex.cpp src/regex_compiler.cpp)
target_link_libraries(qi_query PUBLIC qi::query_model qi::common)

qi_add_test(query test/regex_test.cpp ../../fuzz/regex/regex_fuzz.cpp)
# The regex fuzz target's seed corpus, replayed by RegexTest through the harness.
target_compile_definitions(qi_query_test
                           PRIVATE "QI_REGEX_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/regex/corpus\"")
