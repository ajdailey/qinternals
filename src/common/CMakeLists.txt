qi_add_core_library(common src/csv.cpp src/error.cpp src/exception_text.cpp src/visible_text.cpp)

configure_file(include/qi/common/version.h.in
               "${CMAKE_CURRENT_BINARY_DIR}/generated/include/qi/common/version.h" @ONLY)
target_include_directories(qi_common PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/generated/include")

qi_add_test(common test/csv_test.cpp test/error_test.cpp test/file_extension_test.cpp
            test/process_key_test.cpp test/version_test.cpp test/visible_text_test.cpp)
target_compile_definitions(qi_common_test PRIVATE "QI_TEST_ARCHITECTURE=\"${QI_ARCH}\"")
