#include "qi/common/exception_text.h"

#include <exception>
#include <string_view>

namespace qi {
namespace {

constexpr unsigned char kAsciiEnd = 0x80;

[[nodiscard]] std::wstring Widen(std::string_view text) {
  std::wstring wide;
  wide.reserve(text.size());
  for (const char c : text) {
    const auto byte = static_cast<unsigned char>(c);
    wide.push_back(byte < kAsciiEnd ? static_cast<wchar_t>(byte) : L'?');
  }
  return wide;
}

}  // namespace

std::wstring CurrentExceptionText() {
  try {
    throw;
  } catch (const std::exception& e) {
    return Widen(e.what());
  } catch (...) {
    return L"an exception not derived from std::exception";
  }
}

}  // namespace qi
