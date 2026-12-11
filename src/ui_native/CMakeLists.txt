# The ui native-access library: the undocumented UI interfaces (the uxtheme dark-mode ordinals,
# resolved at run time and probed once, the menu bar's draw messages and the child ids of annotated
# list rows). qi_check_mvc fails a link from any target but qi_ui and this library's tests.
qi_add_ui_native_library(ui_native src/dark_mode.cpp src/list_rows.cpp src/menu_bar.cpp)
target_link_libraries(qi_ui_native PUBLIC qi::native PRIVATE qi::wil)

qi_add_test(ui_native LANE native-access test/dark_mode_test.cpp test/list_rows_test.cpp)
target_link_libraries(qi_ui_native_native_access_test PRIVATE qi::wil comctl32 user32)
