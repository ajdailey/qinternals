// Regex compiler and matcher: the input is UTF-16LE code units, a pattern, then a NUL and the
// subject. Any pattern compiles or is refused without a crash, with and without an ASCII case
// table, and a search enters at most (subject length + 1) * instructions instructions.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/query/regex.h"

namespace {

[[nodiscard]] std::shared_ptr<const qi::query::CaseTable> AsciiUpper() {
  auto table = std::make_shared<qi::query::CaseTable>(qi::query::kCaseTableSize);
  for (std::size_t unit = 0; unit < table->size(); ++unit) {
    table->at(unit) =
        static_cast<wchar_t>(unit >= L'a' && unit <= L'z' ? unit - (L'a' - L'A') : unit);
  }
  return table;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  static const std::shared_ptr<const qi::query::CaseTable> kUpper = AsciiUpper();
  // wchar_t is UTF-16LE on Windows.
  std::wstring text(size / sizeof(wchar_t), L'\0');
  std::memcpy(text.data(), data, text.size() * sizeof(wchar_t));
  const std::size_t split = text.find(L'\0');
  const std::wstring_view pattern = std::wstring_view(text).substr(0, split);
  const std::wstring_view subject =
      split == std::wstring::npos ? std::wstring_view() : std::wstring_view(text).substr(split + 1);
  for (const auto& fold : {std::shared_ptr<const qi::query::CaseTable>(), kUpper}) {
    const std::expected<qi::query::Regex, qi::query::RegexError> regex =
        qi::query::Regex::Compile(pattern, fold);
    if (!regex) {
      if (regex.error().offset > pattern.size()) {
        std::abort();
      }
      continue;
    }
    if (regex->instructions() > qi::query::kMaxInstructions) {
      std::abort();
    }
    std::size_t entered = 0;
    static_cast<void>(regex->Search(subject, std::stop_token(), entered));
    if (entered > (subject.size() + 1) * regex->instructions()) {
      std::abort();
    }
  }
  return 0;
}
