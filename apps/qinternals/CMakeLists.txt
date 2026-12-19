qi_add_executable(qinternals WIN32 main.cpp program.cpp qinternals.rc)
target_link_libraries(qinternals PRIVATE qi::common qi::native qi::workers qi::log qi::settings
                                         qi::startup qi::services qi::etw qi::history qi::snapshot
                                         qi::ui qi::enrich qi::wil)
qi_use_symbol_dlls(qinternals)
add_dependencies(qi_startup_test qinternals)
# RunProgram runs on the UI thread.
qi_apply_ui_thread_bans(qinternals)
