#include "nt/ntdll.h"

namespace qi::native::nt {
namespace {

// The export `name` as a Function pointer, or null. The cast passes through void (*)(), the one
// function pointer type that converts to any other without a type-mismatch warning.
template <typename Function>
[[nodiscard]] Function Resolve(HMODULE ntdll, const char* name) noexcept {
  return reinterpret_cast<Function>(reinterpret_cast<void (*)()>(GetProcAddress(ntdll, name)));
}

[[nodiscard]] NtdllExports ResolveExports() noexcept {
  // ntdll is mapped into every process and never unloaded: the module handle is not owned.
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (ntdll == nullptr) {
    return {};
  }
  return NtdllExports{
      .query_system_information =
          Resolve<NtQuerySystemInformationFn>(ntdll, "NtQuerySystemInformation"),
      .query_object = Resolve<NtQueryObjectFn>(ntdll, "NtQueryObject"),
      .query_key = Resolve<NtQueryKeyFn>(ntdll, "NtQueryKey"),
      .query_information_process =
          Resolve<NtQueryInformationProcessFn>(ntdll, "NtQueryInformationProcess"),
      .query_information_thread =
          Resolve<NtQueryInformationThreadFn>(ntdll, "NtQueryInformationThread"),
      .query_virtual_memory = Resolve<NtQueryVirtualMemoryFn>(ntdll, "NtQueryVirtualMemory"),
      .query_information_file = Resolve<NtQueryInformationFileFn>(ntdll, "NtQueryInformationFile"),
      .get_version = Resolve<RtlGetVersionFn>(ntdll, "RtlGetVersion"),
      .create_file = Resolve<NtCreateFileFn>(ntdll, "NtCreateFile"),
      .set_information_file = Resolve<NtSetInformationFileFn>(ntdll, "NtSetInformationFile"),
      .status_to_win32 = Resolve<RtlNtStatusToDosErrorFn>(ntdll, "RtlNtStatusToDosError"),
  };
}

}  // namespace

const NtdllExports& Ntdll() noexcept {
  static const NtdllExports exports = ResolveExports();
  return exports;
}

}  // namespace qi::native::nt
