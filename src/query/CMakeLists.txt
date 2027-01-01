# The values controllers read: the pattern limits and refusals (regex_error.h), the filter's rules,
# limits and refusals (filter_rule.h).
qi_add_model_library(query_model)

qi_add_core_library(
  query
  src/filter_box.cpp
  src/filter_columns.cpp
  src/folded_text.cpp
  src/regex.cpp
  src/regex_compiler.cpp
  src/row_filter.cpp
  src/rule_value.cpp
  src/stored_rules.cpp)
target_link_libraries(qi_query PUBLIC qi::query_model qi::common)

qi_add_test(
  query
  test/filter_box_test.cpp
  test/filter_corpus_test.cpp
  test/filter_rules_test.cpp
  test/folded_text_test.cpp
  test/regex_test.cpp
  test/row_filter_test.cpp
  test/stored_rules_test.cpp
  ../../fuzz/filter_expr/filter_expr_fuzz.cpp
  ../../fuzz/regex/regex_fuzz.cpp)
# FoldedTextTest reads a private header.
target_include_directories(qi_query_test PRIVATE src)
# The seed corpora, replayed by RegexTest and FilterCorpusTest. With QI_FUZZ_REPLAY the filter_expr
# harness does not define LLVMFuzzerTestOneInput, which the regex harness does.
target_compile_definitions(
  qi_query_test
  PRIVATE QI_FUZZ_REPLAY "QI_REGEX_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/regex/corpus\""
          "QI_FILTER_EXPR_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/filter_expr/corpus\"")
