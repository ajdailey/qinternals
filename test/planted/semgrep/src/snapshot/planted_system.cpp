// Planted: one call per rule on processes, files, the registry, messages and the network, in a
// source no rule excludes. Each rule fires on its line.

#include <windows.h>
#include <winhttp.h>

void PlantedSystem(HWND window, HANDLE process, HKEY key, STARTUPINFOW& start) {
  PROCESS_INFORMATION info{};
  ShellExecuteW(window, L"open", L"mock", nullptr, nullptr, SW_SHOWNORMAL);
  CreateProcessW(nullptr, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &info);
  const wil::unique_handle opened(OpenProcess(SYNCHRONIZE, FALSE, 4));
  DWORD access = PROCESS_ALL_ACCESS;
  TerminateProcess(process, 1);
  AdjustTokenPrivileges(process, FALSE, nullptr, 0, nullptr, nullptr);
  const wil::unique_hfile file(CreateFileW(L"mock", access, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
  GetTempPathW(0, nullptr);
  RegDeleteValueW(key, L"Mock");
  DragAcceptFiles(window, TRUE);
  DWORD ignored = SECURITY_FLAG_IGNORE_UNKNOWN_CA;
  SetSecurityDescriptorDacl(nullptr, TRUE, nullptr, FALSE);
  std::array<wchar_t, MAX_PATH> name{};
  CreateDirectoryW(L"mock", nullptr);
}
