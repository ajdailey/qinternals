qi_add_native_shell_library(native_shell src/known_folder.cpp)
target_link_libraries(qi_native_shell PUBLIC qi::common PRIVATE qi::wil)

qi_add_test(native_shell test/known_folder_test.cpp)
target_link_libraries(qi_native_shell_test PRIVATE qi::native qi::test_support qi::wil)
