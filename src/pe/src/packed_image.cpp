#include "qi/pe/packed_image.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <optional>
#include <string_view>

#include "qi/pe/pe_image.h"

namespace qi::pe {
namespace {

constexpr std::uint32_t kDiscardable = 0x02000000;  // IMAGE_SCN_MEM_DISCARDABLE
constexpr std::uint32_t kExecutable = 0x20000000;   // IMAGE_SCN_MEM_EXECUTE
constexpr std::uint32_t kWritable = 0x80000000;     // IMAGE_SCN_MEM_WRITE

// Section names packers write, compared with case.
constexpr auto kPackerSections = std::to_array<std::string_view>(
    {"UPX0",     "UPX1",     "UPX2",     ".aspack", ".MPRESS1", ".MPRESS2", ".petite",
     ".nsp0",    ".nsp1",    ".nsp2",    ".vmp0",   ".vmp1",    ".vmp2",    ".themida",
     ".winlice", ".enigma1", ".enigma2", "PEC2",    "pec1",     "pec2",     "FSG!"});

// The empty section that links with /INCREMENTAL write.
constexpr std::string_view kIncrementalLink = ".textbss";

[[nodiscard]] bool Has(const Section& section, std::uint32_t flag) noexcept {
  return (section.characteristics & flag) != 0;
}

[[nodiscard]] std::string_view NameOf(const Section& section) {
  const std::string_view all(section.name.data(), section.name.size());
  return all.substr(0, all.find('\0'));
}

[[nodiscard]] bool NamedByAPacker(const Section& section) {
  return std::ranges::contains(kPackerSections, NameOf(section));
}

// Whether `rva` is in the section's range in memory.
[[nodiscard]] bool Holds(const Section& section, std::uint32_t rva) noexcept {
  return rva >= section.virtual_address &&
         rva - section.virtual_address < std::max(section.virtual_size, section.raw_size);
}

}  // namespace

std::optional<PackedMatch> FindPackedSign(const ImageHeaders& headers) {
  const auto first =
      [&headers](PackedRule rule,
                 const std::function<bool(const Section&)>& matches) -> std::optional<PackedMatch> {
    const auto found = std::ranges::find_if(headers.sections, matches);
    if (found == headers.sections.end()) {
      return std::nullopt;
    }
    return PackedMatch{
        .rule = rule,
        .section = static_cast<std::size_t>(std::distance(headers.sections.begin(), found))};
  };
  return first(PackedRule::kSectionName, &NamedByAPacker)
      .or_else([&] {
        return first(PackedRule::kWritableEntryPoint, [&headers](const Section& section) {
          return headers.entry_point != 0 && Holds(section, headers.entry_point) &&
                 Has(section, kExecutable) && Has(section, kWritable) &&
                 !Has(section, kDiscardable);
        });
      })
      .or_else([&] {
        return first(PackedRule::kEmptyExecutableSection, [](const Section& section) {
          return Has(section, kExecutable) && section.raw_size == 0 && section.virtual_size != 0 &&
                 !Has(section, kDiscardable) && NameOf(section) != kIncrementalLink;
        });
      });
}

}  // namespace qi::pe
