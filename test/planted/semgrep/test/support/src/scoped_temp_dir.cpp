// Planted: calls the test support may make, the temporary folder included. The rules that exclude
// tests, and no-shared-temp-folder, which names this file, stay silent.

#include <winhttp.h>

void PlantedExempt(HANDLE process, HKEY key, STARTUPINFOW& start) {
  PROCESS_INFORMATION info{};
  CreateProcessW(nullptr, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &info);
  const wil::unique_handle opened(OpenProcess(SYNCHRONIZE, FALSE, 4));
  TerminateProcess(process, 1);
  AdjustTokenPrivileges(process, FALSE, nullptr, 0, nullptr, nullptr);
  const wil::unique_hfile file(CreateFileW(L"mock", 0, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
  RegDeleteValueW(key, L"Mock");
  SetSecurityDescriptorDacl(nullptr, TRUE, nullptr, FALSE);
  std::array<wchar_t, MAX_PATH> name{};
  GetTempPathW(0, nullptr);
  RemoveDirectoryW(L"mock");
}
