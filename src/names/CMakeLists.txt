# The handle name values (handle_name.h) are a model library of their own.
qi_add_model_library(names_model)

qi_add_core_library(names src/name_resolver.cpp src/name_sources.cpp src/type_table.cpp)
target_link_libraries(qi_names PUBLIC qi::names_model qi::common qi::native qi::workers)

qi_add_test(names test/name_resolver_test.cpp test/name_sources_test.cpp test/type_table_test.cpp)
target_link_libraries(qi_names_test PRIVATE qi::test_support qi::snapshot qi::paths qi::wil)
# Elevated: the blocking fixtures, the 300 terminations and the shutdown with a query blocked.
qi_add_test(names LANE admin test/blocking_test.cpp)
target_link_libraries(qi_names_admin_test PRIVATE qi::test_support qi::snapshot qi::wil)
