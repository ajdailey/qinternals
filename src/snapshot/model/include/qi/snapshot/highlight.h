#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {

// What a process row's fill and state icon mark, in order of precedence: a row in several has the
// first. kNone marks nothing.
enum class HighlightCategory : std::uint8_t {
  kNone,
  kExiting,    // Left the last snapshot; its row stays for one update.
  kNew,        // Joined it.
  kSuspended,  // Every thread suspended.
  kProtected,  // A protection level other than none.
  kPacked,     // Its file has a sign of a packer (enrich::PackedSign): it may be packed.
  kPackaged,   // A package identity.
  kJob,        // In a job.
  kService,    // Hosts a service.
  kDotNet,     // Runs .NET (DotNetResults).
  kOwn,        // Runs as this program's user.
};
// The categories but kNone.
inline constexpr std::array<HighlightCategory, 10> kHighlightCategories{
    HighlightCategory::kExiting,   HighlightCategory::kNew,     HighlightCategory::kSuspended,
    HighlightCategory::kProtected, HighlightCategory::kPacked,  HighlightCategory::kPackaged,
    HighlightCategory::kJob,       HighlightCategory::kService, HighlightCategory::kDotNet,
    HighlightCategory::kOwn};

// 0xRRGGBB.
using Rgb = std::uint32_t;

// The WCAG contrast ratio of two colors, 1 to 21.
[[nodiscard]] double Contrast(Rgb a, Rgb b) noexcept;
// The least contrast a row's text has over its fill.
inline constexpr double kTextContrast = 4.5;
struct TextOnFill {
  Rgb text = 0;
  Rgb fill = 0;
};
// The text color of a dimmed row: `dimmed`'s gray, moved toward black or white, whichever has the
// higher contrast there, only as far as kTextContrast needs.
[[nodiscard]] Rgb DimmedText(const TextOnFill& dimmed) noexcept;

// Each category's switch and its color per theme.
class HighlightPalette {
 public:
  // Each category's default switch and colors (kDefaults, highlight.cpp).
  HighlightPalette();

  [[nodiscard]] bool on(HighlightCategory category) const { return on_.at(Index(category)); }
  [[nodiscard]] Rgb color(HighlightCategory category, bool dark) const {
    return (dark ? dark_ : light_).at(Index(category));
  }
  void Switch(HighlightCategory category, bool on) { on_.at(Index(category)) = on; }
  void SetColor(HighlightCategory category, bool dark, Rgb color) {
    (dark ? dark_ : light_).at(Index(category)) = color;
  }
  [[nodiscard]] static bool DefaultOn(HighlightCategory category) {
    return HighlightPalette().on(category);
  }
  [[nodiscard]] static Rgb DefaultColor(HighlightCategory category, bool dark) {
    return HighlightPalette().color(category, dark);
  }
  // The snapshot columns the categories switched on read.
  [[nodiscard]] ColumnSet Requested() const;

  friend bool operator==(const HighlightPalette&, const HighlightPalette&) = default;

 private:
  static constexpr std::size_t kCount = kHighlightCategories.size();
  // Throws std::out_of_range at the array for kNone.
  [[nodiscard]] static constexpr std::size_t Index(HighlightCategory category) noexcept {
    return static_cast<std::size_t>(category) - 1;
  }

  std::array<bool, kCount> on_{};
  std::array<Rgb, kCount> light_{};
  std::array<Rgb, kCount> dark_{};
};

// What classifies a row beside its own fields.
struct HighlightInputs {
  bool is_new = false;
  bool exiting = false;
  std::wstring own_sid;  // This program's user; empty when it could not be read.
  // Whether the process runs .NET; null when it was not checked.
  const Result<bool>* dot_net = nullptr;
  // What was checked of its file; null for nothing.
  const enrich::FileFacts* file = nullptr;
};

// The sign of a packer in `file`; null without one, for null, and when it was not checked or could
// not be read.
[[nodiscard]] const enrich::PackedSign* PackedSignIn(const enrich::FileFacts* file);

// The first category of `row` that `palette` has switched on. A value not read, or whose query
// failed, leaves the row out of that value's category only.
[[nodiscard]] HighlightCategory Classify(const ProcessRow& row, const HighlightInputs& inputs,
                                         const HighlightPalette& palette);

// The error of the first value the switched-on categories read of `row` that failed; null when
// none did. `dot_net` and `file` are HighlightInputs'.
[[nodiscard]] const Error* ClassifyError(const ProcessRow& row, const HighlightPalette& palette,
                                         const Result<bool>* dot_net = nullptr,
                                         const enrich::FileFacts* file = nullptr);

}  // namespace qi::snapshot
