#include "qi/native/console_output.h"

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <span>
#include <string>

#include "qi/native/text.h"

namespace qi::native {
namespace {

// Calls write(data, count, &written) until every unit is written. False on a failed call or a
// call that writes nothing.
template <typename Unit, typename WriteFunction>
[[nodiscard]] bool WriteAll(std::span<const Unit> units, WriteFunction write) {
  while (!units.empty()) {
    const auto count =
        static_cast<DWORD>(std::min<std::size_t>(units.size(), std::numeric_limits<DWORD>::max()));
    DWORD written = 0;
    if (!write(units.data(), count, &written) || written == 0 || written > count) {
      return false;
    }
    units = units.subspan(written);
  }
  return true;
}

}  // namespace

bool WriteStandard(StandardStream stream, std::wstring_view text) {
  if (text.empty()) {
    return true;
  }
  const DWORD id = stream == StandardStream::kOutput ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE;
  const HANDLE handle = GetStdHandle(id);  // Not owned: the process's standard handle.
  if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD mode = 0;
  if (GetConsoleMode(handle, &mode) != 0) {
    return WriteAll(std::span<const wchar_t>(text),
                    [handle](const wchar_t* data, DWORD count, DWORD* written) {
                      return WriteConsoleW(handle, data, count, written, nullptr) != 0;
                    });
  }
  const Result<std::string> bytes = Utf16ToUtf8(text);
  if (!bytes) {
    return false;
  }
  return WriteAll(std::span<const char>(*bytes),
                  [handle](const char* data, DWORD count, DWORD* written) {
                    return WriteFile(handle, data, count, written, nullptr) != 0;
                  });
}

}  // namespace qi::native
