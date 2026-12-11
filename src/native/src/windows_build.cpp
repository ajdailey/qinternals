#include "qi/native/windows_build.h"

#include <windows.h>

#include <expected>

#include "nt/ntdll.h"

namespace qi::native {

Result<WindowsBuild> QueryWindowsBuild() {
  const nt::RtlGetVersionFn get_version = nt::Ntdll().get_version;
  if (get_version == nullptr) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll!RtlGetVersion"));
  }
  RTL_OSVERSIONINFOW version{};
  version.dwOSVersionInfoSize = sizeof(version);
  const NTSTATUS status = get_version(&version);
  if (status < 0) {
    return std::unexpected(Error::NtStatus(status, L"RtlGetVersion"));
  }
  return WindowsBuild{.major = version.dwMajorVersion,
                      .minor = version.dwMinorVersion,
                      .build = version.dwBuildNumber};
}

}  // namespace qi::native
