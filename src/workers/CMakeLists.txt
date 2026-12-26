qi_add_core_library(
  workers
  src/console_dispatcher.cpp
  src/dispatch_watchdog.cpp
  src/operation.cpp
  src/pool.cpp
  src/process_reads.cpp
  src/task_wrapper.cpp
  src/terminable.cpp
  src/thread_registry.cpp
  src/timer.cpp
  src/workers.cpp)
target_include_directories(qi_workers PRIVATE src)
target_link_libraries(qi_workers PUBLIC qi::common qi::native PRIVATE qi::wil)

qi_add_test(
  workers
  test/abandonable_test.cpp
  test/dispatch_watchdog_test.cpp
  test/dispatcher_test.cpp
  test/hang_watchdog_test.cpp
  test/lifecycle_test.cpp
  test/loader_lock_fixture.cpp
  test/pool_test.cpp
  test/process_reads_test.cpp
  test/release_work_test.cpp
  test/shutdown_test.cpp
  test/stack_capture_lock_test.cpp
  test/task_wrapper_test.cpp
  test/terminable_test.cpp
  test/thread_registry_test.cpp
  test/workers_test.cpp)
target_link_libraries(qi_workers_test PRIVATE qi::test_support qi::wil)
# task_wrapper_test.cpp and thread_registry_test.cpp reach src.
target_include_directories(qi_workers_test PRIVATE src)

add_subdirectory(testing)
