// Planted: calls a test may make. The rules that exclude tests stay silent;
// no-shared-temp-folder, which names one file, fires outside it.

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
