qi_add_core_library(paths src/file_identity.cpp src/local_devices.cpp src/path_map.cpp src/share.cpp)
target_link_libraries(qi_paths PUBLIC qi::common qi::native)

qi_add_test(paths test/file_identity_test.cpp test/path_map_test.cpp
            test/share_test.cpp)
# Workers runs the concurrent misses of PathMapTest.
target_link_libraries(qi_paths_test PRIVATE qi::test_support qi::workers qi::wil)
