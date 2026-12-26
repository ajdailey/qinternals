#include "qi/native/character_kind.h"

#include <windows.h>
// icu.h needs windows.h first.
#include <icu.h>
#include <wil/resource.h>

#include <cstdint>

namespace qi::native {
namespace {

struct Icu {
  decltype(&u_charType) type = nullptr;
  decltype(&u_charDigitValue) digit = nullptr;
};

template <typename Function>
[[nodiscard]] Function Export(HMODULE module, const char* name) {
  return reinterpret_cast<Function>(reinterpret_cast<void (*)()>(GetProcAddress(module, name)));
}

[[nodiscard]] Icu LoadIcu() {
  wil::unique_hmodule module(LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (!module) {
    return {};
  }
  const Icu icu{.type = Export<decltype(Icu::type)>(module.get(), "u_charType"),
                .digit = Export<decltype(Icu::digit)>(module.get(), "u_charDigitValue")};
  if (icu.type == nullptr || icu.digit == nullptr) {
    return {};
  }
  // Kept for the process life: a thread the shutdown leaves behind can still be in it.
  static_cast<void>(module.release());
  return icu;
}

}  // namespace

CharacterFacts FactsOf(char32_t character) {
  static const Icu kIcu = LoadIcu();
  if (kIcu.type == nullptr) {
    return {};
  }
  const auto value = static_cast<UChar32>(character);
  switch (kIcu.type(value)) {
    case U_UPPERCASE_LETTER:
    case U_LOWERCASE_LETTER:
    case U_TITLECASE_LETTER:
    case U_MODIFIER_LETTER:
    case U_OTHER_LETTER:
      return {.kind = CharacterKind::kLetter};
    case U_NON_SPACING_MARK:
    case U_ENCLOSING_MARK:
    case U_COMBINING_SPACING_MARK:
      return {.kind = CharacterKind::kMark};
    case U_DECIMAL_DIGIT_NUMBER:
      return {.kind = CharacterKind::kDigit, .digit = static_cast<std::uint8_t>(kIcu.digit(value))};
    default:
      return {};
  }
}

}  // namespace qi::native
