#include "qi/native/console_output.h"

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/visible_text.h"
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

[[nodiscard]] HANDLE HandleOf(StandardStream stream) noexcept {
  // Not owned: the process's standard handle.
  return GetStdHandle(stream == StandardStream::kOutput ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
}

[[nodiscard]] bool IsConsole(HANDLE handle) noexcept {
  DWORD mode = 0;
  return GetConsoleMode(handle, &mode) != 0;
}

}  // namespace

bool WriteStandard(StandardStream stream, std::wstring_view text) {
  if (text.empty()) {
    return true;
  }
  const HANDLE handle = HandleOf(stream);
  if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  if (IsConsole(handle)) {
    return WriteAll(std::span<const wchar_t>(text),
                    [handle](const wchar_t* data, DWORD count, DWORD* written) {
                      return WriteConsoleW(handle, data, count, written, nullptr) != 0;
                    });
  }
  const Result<std::string> bytes = Utf16ToUtf8(text, InvalidText::kReplace);
  if (!bytes) {
    return false;
  }
  return WriteAll(std::span<const char>(*bytes),
                  [handle](const char* data, DWORD count, DWORD* written) {
                    return WriteFile(handle, data, count, written, nullptr) != 0;
                  });
}

std::wstring StandardLine(std::wstring line, LineKind kind, bool console) {
  return kind == LineKind::kText || console ? VisibleText(std::move(line)) : line;
}

bool WriteStandardLine(StandardStream stream, std::wstring line, LineKind kind) {
  std::wstring text = StandardLine(std::move(line), kind, IsConsole(HandleOf(stream)));
  text.append(L"\r\n");
  return WriteStandard(stream, text);
}

}  // namespace qi::native
