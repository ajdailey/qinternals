cmake_minimum_required(VERSION 3.28)

# Planted violations of the build checks, one case per QI_PLANTED value. Never part of the
# product build: scripts/check-planted.ps1 configures and builds each case from its own build
# directory and fails unless the case's check fires. Case none builds the clean counterparts.
project(QInternalsPlanted LANGUAGES CXX)

get_filename_component(QI_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
list(APPEND CMAKE_MODULE_PATH "${QI_REPO}/cmake")
include(QiSettings)
include(QiFlags)
include(QiTargets)
# The helpers depend on a format target; this project formats nothing.
add_custom_target(format)

enable_testing()
include(GoogleTest)
add_subdirectory("${QI_REPO}/third_party" third_party)

set(QI_PLANTED "" CACHE STRING "The planted case to build")
if(QI_PLANTED STREQUAL "none")
  # Clean counterparts: a core library with its test, a controller library and a ui library.
  # The core and ui libraries include a WIL header, the ui one under the bans. The ui library is
  # allowed to link a ui native-access library.
  qi_add_core_library(planted_clean clean.cpp clean_wil.cpp)
  target_link_libraries(qi_planted_clean PRIVATE qi::wil)
  qi_add_test(planted_clean clean_test.cpp)
  qi_add_controller_library(planted_clean_controller clean.cpp)
  qi_add_ui_library(planted_clean_view clean.cpp clean_wil.cpp)
  target_link_libraries(qi_planted_clean_view PRIVATE qi::wil)
  qi_add_ui_native_library(planted_clean_native clean.cpp)
  qi_allow_ui_native(qi_planted_clean_view)
  target_link_libraries(qi_planted_clean_view PRIVATE qi::planted_clean_native)
  # A core library named for the native_shell library links it, and a core consumer links that one.
  qi_add_native_shell_library(planted_clean_shell clean.cpp)
  qi_add_core_library(planted_clean_folders clean.cpp)
  qi_allow_native_shell(qi_planted_clean_folders)
  target_link_libraries(qi_planted_clean_folders PRIVATE qi::planted_clean_shell)
  qi_add_core_library(planted_clean_consumer clean.cpp)
  target_link_libraries(qi_planted_clean_consumer PUBLIC qi::planted_clean_folders)
  # A controller reaches a component's model library through a services library.
  add_subdirectory(component)
  qi_add_core_library(planted_service clean.cpp)
  target_link_libraries(qi_planted_service PUBLIC qi::planted_component_model
                        PRIVATE qi::planted_component)
  qi_add_controller_library(planted_model_controller controller_model.cpp)
  target_link_libraries(qi_planted_model_controller PUBLIC qi::planted_service)
elseif(QI_PLANTED STREQUAL "mvc-link-system")
  # A core library links user32 directly.
  qi_add_core_library(planted_core clean.cpp)
  target_link_libraries(qi_planted_core PRIVATE user32)
elseif(QI_PLANTED STREQUAL "mvc-link-ui")
  # A core library reaches a ui library through an interface library.
  qi_add_ui_library(planted_view clean.cpp)
  add_library(planted_bridge INTERFACE)
  target_link_libraries(planted_bridge INTERFACE qi::planted_view)
  qi_add_core_library(planted_core clean.cpp)
  target_link_libraries(qi_planted_core PUBLIC planted_bridge)
elseif(QI_PLANTED STREQUAL "mvc-compile")
  # A core source calls a user32 function: NOUSER leaves it undeclared.
  qi_add_core_library(planted_core mvc_compile.cpp)
elseif(QI_PLANTED STREQUAL "mvc-import")
  # A core test executable imports user32 through its own declaration and #pragma comment(lib).
  qi_add_core_library(planted_core clean.cpp)
  qi_add_test(planted_core mvc_import_test.cpp)
elseif(QI_PLANTED STREQUAL "bans-sleep")
  qi_add_controller_library(planted_controller bans_sleep.cpp)
elseif(QI_PLANTED STREQUAL "bans-sleep-ui")
  # The same call in a ui library.
  qi_add_ui_library(planted_view bans_sleep.cpp)
elseif(QI_PLANTED STREQUAL "bans-wmacro")
  # CreateFile is a macro for CreateFileW.
  qi_add_controller_library(planted_controller bans_wmacro.cpp)
elseif(QI_PLANTED STREQUAL "bans-ui")
  qi_add_ui_library(planted_view bans_ui.cpp)
elseif(QI_PLANTED STREQUAL "bans-ui-cowait")
  # The ui-only names: declared only without NOUSER.
  qi_add_ui_library(planted_view bans_ui_cowait.cpp)
elseif(QI_PLANTED STREQUAL "bans-ui-msgwait")
  qi_add_ui_library(planted_view bans_ui_msgwait.cpp)
elseif(QI_PLANTED STREQUAL "bans-ui-sendtimeout")
  qi_add_ui_library(planted_view bans_ui_sendtimeout.cpp)
elseif(QI_PLANTED STREQUAL "sources-extension")
  # A C++ extension outside cmake/cpp_extensions.txt: format, clang-tidy and Semgrep miss it.
  qi_add_core_library(planted_core clean.cpp planted.c++)
elseif(QI_PLANTED STREQUAL "sources-extension-case")
  # An uppercase form of a listed extension.
  qi_add_core_library(planted_core clean.cpp planted.CPP)
elseif(QI_PLANTED STREQUAL "bans-account")
  qi_add_controller_library(planted_controller bans_account.cpp)
elseif(QI_PLANTED STREQUAL "bans-iocp")
  qi_add_controller_library(planted_controller bans_iocp.cpp)
elseif(QI_PLANTED STREQUAL "bans-winsock")
  qi_add_controller_library(planted_controller bans_winsock.cpp)
elseif(QI_PLANTED STREQUAL "bans-scm")
  qi_add_controller_library(planted_controller bans_scm.cpp)
elseif(QI_PLANTED STREQUAL "bans-reg-legacy")
  qi_add_controller_library(planted_controller bans_reg_legacy.cpp)
elseif(QI_PLANTED STREQUAL "bans-trust")
  qi_add_controller_library(planted_controller bans_trust.cpp)
elseif(QI_PLANTED STREQUAL "bans-ui-inputidle")
  qi_add_ui_library(planted_view bans_ui_inputidle.cpp)
elseif(QI_PLANTED STREQUAL "controller-component-include")
  # A controller includes a header of a component that services links PRIVATE.
  add_subdirectory(component)
  qi_add_core_library(planted_service clean.cpp)
  target_link_libraries(qi_planted_service PUBLIC qi::planted_component_model
                        PRIVATE qi::planted_component)
  qi_add_controller_library(planted_controller controller_component.cpp)
  target_link_libraries(qi_planted_controller PUBLIC qi::planted_service)
elseif(QI_PLANTED STREQUAL "ui-native-link")
  # A ui library other than the one qi_allow_ui_native names links a ui native-access library.
  qi_add_ui_native_library(planted_native clean.cpp)
  qi_add_ui_library(planted_view clean.cpp)
  target_link_libraries(qi_planted_view PRIVATE qi::planted_native)
elseif(QI_PLANTED STREQUAL "native-shell-link")
  # A core library qi_allow_native_shell does not name links the native_shell library.
  qi_add_native_shell_library(planted_shell clean.cpp)
  qi_add_core_library(planted_model clean.cpp)
  target_link_libraries(qi_planted_model PRIVATE qi::planted_shell)
elseif(QI_PLANTED STREQUAL "switch")
  qi_add_core_library(planted_core switch.cpp)
else()
  message(FATAL_ERROR "Unknown QI_PLANTED case '${QI_PLANTED}'.")
endif()

qi_check_mvc()
