# The published values (published.h) are a model library of their own.
qi_add_model_library(history_model)
target_link_libraries(qi_history_model INTERFACE qi::snapshot_model)

qi_add_core_library(history src/ambient_refresh.cpp src/counter_history.cpp)
target_link_libraries(qi_history PUBLIC qi::history_model qi::common qi::snapshot qi::workers)

qi_add_test(history test/ambient_refresh_test.cpp test/counter_history_test.cpp)
target_link_libraries(qi_history_test PRIVATE qi::test_support qi::wil)
