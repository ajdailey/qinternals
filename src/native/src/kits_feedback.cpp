#include "qi/native/kits_feedback.h"

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <expected>
#include <format>
#include <utility>

#include "kits_feedback_redirect.h"
#include "qi/native/console_output.h"
#include "qi/native/threads.h"

namespace qi::native {
namespace {

[[nodiscard]] bool Absent(LSTATUS status) noexcept {
  return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

[[nodiscard]] KitsFeedback KitsFeedbackIn(HKEY root, const wchar_t* path) noexcept {
  wil::unique_hkey key;
  const LSTATUS opened = RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, key.put());
  if (opened != ERROR_SUCCESS) {
    return Absent(opened) ? KitsFeedback::kOff : KitsFeedback::kOn;
  }
  DWORD type = REG_NONE;
  DWORD value = 0;
  DWORD size = sizeof(value);
  // Another type can need more room: ERROR_MORE_DATA, which counts as on.
  const LSTATUS read =
      RegGetValueW(key.get(), nullptr, L"OptIn", RRF_RT_ANY | RRF_NOEXPAND, &type, &value, &size);
  if (read != ERROR_SUCCESS) {
    return Absent(read) ? KitsFeedback::kOff : KitsFeedback::kOn;
  }
  return type == REG_DWORD && size == sizeof(value) && value == 0 ? KitsFeedback::kOff
                                                                  : KitsFeedback::kOn;
}

}  // namespace

KitsFeedback KitsFeedbackBelow(HKEY root) noexcept {
  return std::ranges::all_of(kKitsFeedbackKeys,
                             [root](const wchar_t* path) {
                               return KitsFeedbackIn(root, path) == KitsFeedback::kOff;
                             })
             ? KitsFeedback::kOff
             : KitsFeedback::kOn;
}

KitsFeedback QueryKitsFeedback() noexcept { return KitsFeedbackBelow(HKEY_LOCAL_MACHINE); }

Result<LocalMachineRedirect> LocalMachineRedirect::Set() {
  wil::unique_hkey hardware;
  const LSTATUS opened =
      RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE", 0, KEY_READ, hardware.put());
  if (opened != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(static_cast<std::uint32_t>(opened), L"RegOpenKeyExW(HKLM\\HARDWARE)"));
  }
  for (const wchar_t* path : kKitsFeedbackKeys) {
    wil::unique_hkey below;
    const LSTATUS status = RegOpenKeyExW(hardware.get(), path, 0, KEY_QUERY_VALUE, below.put());
    if (!Absent(status)) {
      return std::unexpected(Error::Win32(status == ERROR_SUCCESS
                                              ? static_cast<std::uint32_t>(ERROR_ALREADY_EXISTS)
                                              : static_cast<std::uint32_t>(status),
                                          std::format(L"HKLM\\HARDWARE\\{}", path)));
    }
  }
  // The system keeps its own reference to the key.
  const LSTATUS set = RegOverridePredefKey(HKEY_LOCAL_MACHINE, hardware.get());
  if (set != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(static_cast<std::uint32_t>(set), L"RegOverridePredefKey(HKLM)"));
  }
  return LocalMachineRedirect();
}

LocalMachineRedirect::LocalMachineRedirect(LocalMachineRedirect&& other) noexcept
    : set_(std::exchange(other.set_, false)) {}

LocalMachineRedirect::~LocalMachineRedirect() {
  if (!set_ || RegOverridePredefKey(HKEY_LOCAL_MACHINE, nullptr) == ERROR_SUCCESS) {
    return;
  }
  constexpr const wchar_t* kReason = L"HKEY_LOCAL_MACHINE could not be restored: ending\r\n";
  static_cast<void>(WriteStandard(StandardStream::kError, kReason));
  OutputDebugStringW(kReason);  // The GUI program has no stderr.
  TerminateThisProcess(kNoLocalMachineExitCode);
}

}  // namespace qi::native
