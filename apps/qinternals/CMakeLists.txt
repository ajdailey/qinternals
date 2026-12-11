qi_add_executable(qinternals WIN32 main.cpp program.cpp qinternals.rc)
target_link_libraries(qinternals PRIVATE qi::common qi::native qi::workers qi::log qi::settings
                                         qi::startup qi::services qi::history qi::snapshot qi::ui
                                         qi::wil)
# RunProgram runs on the UI thread.
qi_apply_ui_thread_bans(qinternals)
