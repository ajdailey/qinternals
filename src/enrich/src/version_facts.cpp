#include "qi/enrich/version_facts.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "image_headers.h"

namespace qi::enrich {
namespace {

constexpr std::wstring_view kFileVersion = L"FileVersion";

[[nodiscard]] std::wstring StringOf(const pe::VersionStringTable& table, std::wstring_view key) {
  const auto found = std::ranges::find(table.strings, key, &pe::VersionString::key);
  if (found == table.strings.end()) {
    return {};
  }
  // Without the spaces and line breaks around it: some files fill a string they have no text for
  // with them.
  constexpr std::wstring_view kBlank = L" \t\r\n";
  const std::wstring& text = found->value;
  const std::size_t start = text.find_first_not_of(kBlank);
  return start == std::wstring::npos
             ? std::wstring()
             : text.substr(start, text.find_last_not_of(kBlank) - start + 1);
}

[[nodiscard]] VersionFacts StringsOf(const pe::VersionStringTable& table) {
  return {.company = StringOf(table, L"CompanyName"),
          .description = StringOf(table, L"FileDescription"),
          .product = StringOf(table, L"ProductName"),
          .file_version = StringOf(table, kFileVersion)};
}

}  // namespace

std::wstring FileVersionText(const pe::FixedFileInfo& fixed) {
  constexpr unsigned kPartBits = 16;
  constexpr std::uint64_t kPartMask = 0xFFFF;
  const std::uint64_t value = fixed.file_version;
  return std::format(L"{}.{}.{}.{}", (value >> (3 * kPartBits)) & kPartMask,
                     (value >> (2 * kPartBits)) & kPartMask, (value >> kPartBits) & kPartMask,
                     value & kPartMask);
}

VersionFacts FactsOf(const pe::VersionInfo& version) {
  std::vector<const pe::VersionStringTable*> tables;
  tables.reserve(version.tables.size());
  for (const pe::VersionStringTable& table : version.tables) {
    tables.push_back(&table);
  }
  std::ranges::stable_sort(tables, {}, [](const pe::VersionStringTable* table) {
    return pe::LanguageRank(table->language);
  });
  VersionFacts facts;
  for (const pe::VersionStringTable* table : tables) {
    VersionFacts candidate = StringsOf(*table);
    if (!candidate.company.empty() || !candidate.description.empty() ||
        !candidate.product.empty()) {
      facts = std::move(candidate);
      break;
    }
    if (facts.file_version.empty()) {
      facts.file_version = std::move(candidate.file_version);
    }
  }
  if (version.fixed) {
    facts.file_version = FileVersionText(*version.fixed);
  }
  return facts;
}

Result<VersionFacts> ReadVersionFacts(std::uint64_t size, const pe::ReadRange& read) {
  const Result<std::optional<pe::ImageHeaders>> headers = detail::ReadImageHeaders(size, read);
  if (!headers) {
    return std::unexpected(headers.error());
  }
  if (!headers->has_value()) {
    return VersionFacts{};  // No PE image: a data file, for one.
  }
  const Result<std::vector<std::byte>> resource = pe::ReadVersionResource(**headers, size, read);
  if (!resource) {
    if (resource.error().code() == pe::kErrorResourceTypeNotFound) {
      return VersionFacts{};
    }
    return std::unexpected(resource.error());
  }
  return pe::ParseVersionResource(*resource).transform(&FactsOf);
}

}  // namespace qi::enrich
