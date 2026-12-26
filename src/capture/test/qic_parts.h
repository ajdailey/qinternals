// A capture file taken apart into its sections, so that a test changes one and puts them together
// with hashes that fit.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "qic_format.h"

namespace qi::capture::test {

struct QicPart {
  detail::IndexEntry entry{};
  std::vector<std::byte> content{};  // Uncompressed.
};

// What File does wrong on purpose.
struct QicFaults {
  // Changes an entry after its sizes, offset and hash are set.
  std::function<void(std::size_t number, detail::IndexEntry& entry)> entry{};
  // Changes the trailer's 56 bytes.
  std::function<void(std::span<std::byte> trailer)> trailer{};
};

class QicParts {
 public:
  // The sections of a good file.
  explicit QicParts(std::span<const std::byte> file);

  // The file with every section stored uncompressed. Kind, segment and count are the entries' own.
  [[nodiscard]] std::vector<std::byte> File(const QicFaults& faults = {}) const;

  // The first section of the kind.
  [[nodiscard]] QicPart& First(detail::SectionKind kind);
  [[nodiscard]] std::vector<QicPart>& all() noexcept { return parts_; }

 private:
  std::vector<QicPart> parts_;
};

// A field's place in a section or a record, as docs/qic-format.md has it.
struct FieldAt {
  std::size_t at = 0;
  std::size_t width = 0;
};

namespace field {
namespace header {
inline constexpr FieldAt kVersion{.at = 8, .width = 4};
inline constexpr FieldAt kSize{.at = 12, .width = 4};
inline constexpr FieldAt kArchitecture{.at = 40, .width = 4};
inline constexpr FieldAt kOffset{.at = 44, .width = 4};
inline constexpr FieldAt kFrequency{.at = 48, .width = 8};
inline constexpr FieldAt kCounter{.at = 56, .width = 8};
inline constexpr FieldAt kSystemTime{.at = 64, .width = 8};
inline constexpr FieldAt kStacks{.at = 72, .width = 4};
inline constexpr FieldAt kFilter{.at = 76, .width = 4};
}  // namespace header
namespace counts {
inline constexpr FieldAt kFirst{.at = 0, .width = 8};
inline constexpr FieldAt kRows{.at = 8, .width = 8};
inline constexpr FieldAt kDiscarded{.at = 16, .width = 8};
inline constexpr FieldAt kFirstLoss{.at = 24, .width = 8};
inline constexpr FieldAt kLastLoss{.at = 72, .width = 8};
inline constexpr FieldAt kElapsed{.at = 80, .width = 8};
inline constexpr FieldAt kComplete{.at = 88, .width = 4};
inline constexpr FieldAt kEnded{.at = 92, .width = 4};
inline constexpr FieldAt kReason{.at = 96, .width = 2};
}  // namespace counts
namespace names {
inline constexpr FieldAt kDrives{.at = 0, .width = 4};
inline constexpr FieldAt kLetter{.at = 4, .width = 2};
inline constexpr FieldAt kDevice{.at = 6, .width = 2};
}  // namespace names
namespace row {
inline constexpr FieldAt kTime{.at = 0, .width = 8};
inline constexpr FieldAt kDuration{.at = 8, .width = 8};
inline constexpr FieldAt kProcess{.at = 32, .width = 4};
inline constexpr FieldAt kPath{.at = 40, .width = 4};
inline constexpr FieldAt kDetail{.at = 44, .width = 4};
inline constexpr FieldAt kFrames{.at = 64, .width = 2};
inline constexpr FieldAt kKind{.at = 66, .width = 1};
}  // namespace row
namespace frame_row {
inline constexpr FieldAt kModule{.at = 8, .width = 4};
}  // namespace frame_row
namespace module_row {
inline constexpr FieldAt kPath{.at = 16, .width = 4};
}  // namespace module_row
namespace process_row {
inline constexpr FieldAt kImage{.at = 16, .width = 4};
inline constexpr FieldAt kCommandLine{.at = 20, .width = 4};
}  // namespace process_row
namespace text {
inline constexpr FieldAt kUnits{.at = 0, .width = 2};
}  // namespace text
namespace trailer {
inline constexpr FieldAt kOffset{.at = 0, .width = 8};
inline constexpr FieldAt kEntries{.at = 8, .width = 4};
inline constexpr FieldAt kReserved{.at = 12, .width = 4};
inline constexpr FieldAt kDigest{.at = 16, .width = 4};
inline constexpr FieldAt kMagic{.at = 48, .width = 1};
}  // namespace trailer
}  // namespace field

// Writes the low bytes of `value` in little-endian over the field.
void SetBytes(std::span<std::byte> bytes, FieldAt field, std::uint64_t value);

}  // namespace qi::capture::test
