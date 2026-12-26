// Planted: a child process started and ended. child-processes-in-named-files and
// process-changes-in-named-files name this file and stay silent; child-process-image-path fires on
// the null program path.

#include <windows.h>

void PlantedChild(wchar_t* line, STARTUPINFOW& start) {
  PROCESS_INFORMATION info{};
  CreateProcessW(nullptr, line, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &info);
  TerminateProcess(info.hProcess, 0);
}
