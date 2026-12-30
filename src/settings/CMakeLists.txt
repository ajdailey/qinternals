qi_add_core_library(settings src/location.cpp src/make_room.cpp src/run_user.cpp src/settings.cpp
                    src/settings_file.cpp src/store.cpp)
target_link_libraries(qi_settings PUBLIC qi::common qi::native)

qi_add_test(settings test/location_test.cpp test/make_room_test.cpp test/settings_file_test.cpp test/store_test.cpp
            ../../fuzz/settings/settings_fuzz.cpp)
target_include_directories(qi_settings_test PRIVATE src)
target_link_libraries(qi_settings_test PRIVATE qi::test_support qi::wil advapi32)
# The settings fuzz target's seed corpus, replayed by SettingsFileTest through the harness.
target_compile_definitions(
  qi_settings_test PRIVATE "QI_SETTINGS_CORPUS=L\"${PROJECT_SOURCE_DIR}/fuzz/settings/corpus\"")
