# The Win32 views of qinternals.exe (layer 9): a ui library, so the UI-thread bans apply, and the
# one target allowed to link the ui native-access library. ui_icons.rc is configured with the
# repository's absolute path; qinternals.rc and the GUI test's .rc include it and ui_strings.rc.
set(QI_REPO "${PROJECT_SOURCE_DIR}")
configure_file(ui_icons.rc.in "${CMAKE_CURRENT_BINARY_DIR}/rc/ui_icons.rc" @ONLY)
configure_file(test/ui_test.rc.in "${CMAKE_CURRENT_BINARY_DIR}/rc/ui_test.rc" @ONLY)

qi_add_ui_library(
  ui
  src/about_dialog.cpp
  src/accessible_names.cpp
  src/app.cpp
  src/busy_cursor.cpp
  src/check_list.cpp
  src/chrome_paint.cpp
  src/color_chooser.cpp
  src/column_dialogs.cpp
  src/com_security.cpp
  src/dialog.cpp
  src/elevation_banner.cpp
  src/explorer_launcher.cpp
  src/folder_picker.cpp
  src/handle_cells.cpp
  src/handles_page.cpp
  src/handles_pane.cpp
  src/header_text.cpp
  src/header_totals.cpp
  src/highlight_dialog.cpp
  src/icons.cpp
  src/image_icons.cpp
  src/list_columns.cpp
  src/lower_pane.cpp
  src/main_window.cpp
  src/main_window_handles.cpp
  src/main_window_layout.cpp
  src/main_window_menus.cpp
  src/main_window_modules.cpp
  src/main_window_network.cpp
  src/main_window_processes.cpp
  src/main_window_signatures.cpp
  src/main_window_symbols.cpp
  src/main_window_view.cpp
  src/metrics.cpp
  src/modal_shells.cpp
  src/module_cells.cpp
  src/modules_page.cpp
  src/modules_pane.cpp
  src/network_cells.cpp
  src/network_page.cpp
  src/network_page_rows.cpp
  src/process_cells.cpp
  src/processes_dialogs.cpp
  src/processes_page.cpp
  src/processes_page_rows.cpp
  src/redraw_pause.cpp
  src/report_list.cpp
  src/row_colors.cpp
  src/search_page.cpp
  src/search_page_rows.cpp
  src/strings.cpp
  src/symbols_dialog.cpp
  src/text_window.cpp
  src/theme.cpp
  src/win32_dispatcher.cpp
  src/win32_dispatcher_spans.cpp
  src/win32_gui_resources.cpp
  src/win32_launcher.cpp
  src/window.cpp
  src/window_moves.cpp)
qi_allow_ui_native(qi_ui)
target_include_directories(qi_ui PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/rc")
target_link_libraries(
  qi_ui
  PUBLIC qi::common qi::controllers qi::services qi::workers qi::wil
  PRIVATE qi::ui_native qi::native advapi32 comctl32 comdlg32 dwmapi gdi32 ole32 oleaut32 shell32 user32
          uxtheme)

# Default lane, without a window: the header totals' text, a list cell's and the COM security.
qi_add_test(ui test/com_security_test.cpp test/header_text_test.cpp test/item_text_test.cpp)
# The private descriptor of the COM callers.
target_include_directories(qi_ui_test PRIVATE src)
target_link_libraries(qi_ui_test PRIVATE qi::native qi::test_support qi::wil advapi32 ole32)

# ui_test.rc gives the executable the GUI's strings, icons, the About strings and the program's
# manifest (Common Controls 6, per-monitor DPI), so the linker writes none.
qi_add_test(
  ui
  LANE gui
  test/dialog_test.cpp
  test/elevation_banner_test.cpp
  test/explorer_launcher_test.cpp
  test/gdi_settle.cpp
  test/gui_fixture.cpp
  test/gui_thread_calibration_test.cpp
  test/handles_tab_test.cpp
  test/highlight_dialog_test.cpp
  test/icon_swaps_test.cpp
  test/image_icons_test.cpp
  test/list_columns_test.cpp
  test/list_theme_test.cpp
  test/main_window_layout_test.cpp
  test/main_window_menu_test.cpp
  test/main_window_test.cpp
  test/mock_processes.cpp
  test/modal_shells_test.cpp
  test/modules_tab_test.cpp
  test/network_tab_test.cpp
  test/processes_choices_test.cpp
  test/processes_header_gui_test.cpp
  test/processes_paint_test.cpp
  test/processes_tab_test.cpp
  test/processes_traffic_gui_test.cpp
  test/signatures_test.cpp
  test/program_test.cpp
  ../../apps/qinternals/program.cpp
  test/search_tab_open_test.cpp
  test/stall_file.cpp
  test/symbols_dialog_test.cpp
  test/theme_test.cpp
  test/toolbar_test.cpp
  "${CMAKE_CURRENT_BINARY_DIR}/rc/ui_test.rc"
  test/ui_strings_test.cpp
  test/uia_names_test.cpp
  test/win32_dispatcher_test.cpp
  test/window_focus_test.cpp
  test/window_moves_test.cpp)
target_link_libraries(qi_ui_gui_test PRIVATE qi::test_support qi::test_support_ui qi::native_testing qi::log qi::startup
                                             qi::settings qi::history qi::snapshot qi::enrich qi::etw
                                             qi::wil comctl32 dwmapi gdi32 ole32 oleaut32 propsys
                                             user32)
qi_use_symbol_dlls(qi_ui_gui_test)
# ProgramTest runs the program's RunProgram; enricher_fakes.h comes from the enrich tests,
# counting.h (the counters' source seam) from services.
target_include_directories(qi_ui_gui_test PRIVATE "${PROJECT_SOURCE_DIR}/apps/qinternals"
                                                  "${PROJECT_SOURCE_DIR}/src/enrich/test"
                                                  "${PROJECT_SOURCE_DIR}/src/services/src")
target_link_options(qi_ui_gui_test PRIVATE /MANIFEST:NO)
# UiStringsTest reads the ids of ui_resource_ids.h.
target_compile_definitions(qi_ui_gui_test PRIVATE "QI_SOURCE_DIR=L\"${PROJECT_SOURCE_DIR}\"")
