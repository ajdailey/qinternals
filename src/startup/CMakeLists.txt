qi_add_core_library(startup src/about.cpp src/startup.cpp src/usage.cpp)
target_link_libraries(qi_startup PUBLIC qi::common qi::native qi::log qi::settings)

# about_test.rc gives the executable the About string table.
qi_add_test(startup test/about_test.cpp test/about_test.rc test/startup_test.cpp
            test/usage_test.cpp)
target_link_libraries(qi_startup_test PRIVATE qi::test_support)
