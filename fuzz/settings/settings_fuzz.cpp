// qinternals.conf parser: any input parses or is refused without a crash, and what parses
// serializes and parses back to the same values.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "qi/settings/settings_file.h"

namespace {

constexpr std::size_t kVersionLine = 10;  // "version=1\n"

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const auto bytes = std::as_bytes(std::span(data, size));
  const auto values = qi::settings::ParseSettings(bytes);
  if (!values) {
    return 0;
  }
  const auto serialized = qi::settings::SerializeSettings(*values);
  if (!serialized) {
    // A value the parser accepted serializes, except past the cap: the serializer adds
    // "version=1\n" to a file without one.
    if (serialized.error().problem != qi::settings::SettingsProblem::kTooLarge ||
        size + kVersionLine <= qi::settings::kSettingsFileCap) {
      std::abort();
    }
    return 0;
  }
  const auto again = qi::settings::ParseSettings(*serialized);
  if (!again || *again != *values) {
    std::abort();
  }
  return 0;
}
