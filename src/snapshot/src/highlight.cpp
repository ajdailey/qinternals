#include "qi/snapshot/highlight.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "qi/common/expected.h"

namespace qi::snapshot {
namespace {

// What a category starts as: whether it is on, and its fills, each of which gives the theme's text
// (black, or 0xE6E6E6) a contrast of at least 4.5 (HighlightPaletteTest).
struct Defaults {
  HighlightCategory category;
  bool on;
  Rgb light;
  Rgb dark;
};
constexpr std::array<Defaults, kHighlightCategories.size()> kDefaults{{
    {.category = HighlightCategory::kExiting, .on = true, .light = 0xFF9E94, .dark = 0x7A2E2A},
    {.category = HighlightCategory::kNew, .on = true, .light = 0xA8E6A1, .dark = 0x2C5E2E},
    {.category = HighlightCategory::kSuspended, .on = true, .light = 0xC4C4C4, .dark = 0x585858},
    {.category = HighlightCategory::kProtected, .on = true, .light = 0xDDB8FF, .dark = 0x5B3A78},
    {.category = HighlightCategory::kPacked, .on = true, .light = 0xFFB03B, .dark = 0x8C4A00},
    {.category = HighlightCategory::kPackaged, .on = true, .light = 0x8FE0E0, .dark = 0x1F5C5C},
    {.category = HighlightCategory::kJob, .on = true, .light = 0xDDBB92, .dark = 0x6B4A23},
    {.category = HighlightCategory::kService, .on = true, .light = 0xFFC4DE, .dark = 0x74385A},
    {.category = HighlightCategory::kDotNet, .on = true, .light = 0xF5E663, .dark = 0x5C5A1A},
    {.category = HighlightCategory::kOwn, .on = true, .light = 0xC6D8FF, .dark = 0x2F4570},
}};

constexpr unsigned kRedShift = 16;
constexpr unsigned kGreenShift = 8;
constexpr std::array<unsigned, 3> kChannelShifts{kRedShift, kGreenShift, 0};
constexpr Rgb kChannel = 0xFF;

[[nodiscard]] double Luminance(Rgb color) noexcept {
  // WCAG 2 relative luminance of sRGB.
  const auto linear = [color](unsigned shift) {
    constexpr double kMax = 255.0;
    constexpr double kKnee = 0.04045;
    constexpr double kSlope = 12.92;
    constexpr double kOffset = 0.055;
    constexpr double kGamma = 2.4;
    const double value = static_cast<double>((color >> shift) & kChannel) / kMax;
    return value <= kKnee ? value / kSlope : std::pow((value + kOffset) / (1 + kOffset), kGamma);
  };
  constexpr double kRed = 0.2126;
  constexpr double kGreen = 0.7152;
  constexpr double kBlue = 0.0722;
  return (kRed * linear(kRedShift)) + (kGreen * linear(kGreenShift)) + (kBlue * linear(0));
}

// Whether `value` was read and `holds` of it.
template <typename T, typename Predicate>
[[nodiscard]] bool Holds(const std::optional<Result<T>>& value, Predicate holds) {
  return value && *value && holds(**value);
}

template <typename T>
[[nodiscard]] const Error* ErrorOf(const std::optional<Result<T>>& value) {
  return value && !*value ? &value->error() : nullptr;
}

[[nodiscard]] bool Belongs(const ProcessRow& row, const HighlightInputs& inputs,
                           HighlightCategory category) {
  switch (category) {
    case HighlightCategory::kExiting:
      return inputs.exiting;
    case HighlightCategory::kNew:
      return inputs.is_new;
    case HighlightCategory::kSuspended:
      return row.suspended == true;
    case HighlightCategory::kProtected:
      return Holds(row.protection, [](native::ProtectionLevel level) {
        return level != native::ProtectionLevel::kNone;
      });
    case HighlightCategory::kPacked:
      return PackedSignIn(inputs.file) != nullptr;
    case HighlightCategory::kPackaged:
      return Holds(row.package, [](const std::wstring& name) { return !name.empty(); });
    case HighlightCategory::kJob:
      return Holds(row.in_job, [](bool in_job) { return in_job; });
    case HighlightCategory::kService:
      return Holds(row.services, [](const auto& names) { return !names.empty(); });
    case HighlightCategory::kDotNet:
      return inputs.dot_net != nullptr && *inputs.dot_net && **inputs.dot_net;
    case HighlightCategory::kOwn:
      return Holds(row.user, [&inputs](const UserAccount& account) {
        return !inputs.own_sid.empty() && account.sid == inputs.own_sid;
      });
    case HighlightCategory::kNone:
      break;
  }
  return false;
}

}  // namespace

double Contrast(Rgb a, Rgb b) noexcept {
  constexpr double kFlare = 0.05;
  const auto [dark, light] = std::minmax({Luminance(a), Luminance(b)});
  return (light + kFlare) / (dark + kFlare);
}

Rgb DimmedText(const TextOnFill& dimmed) noexcept {
  constexpr Rgb kBlack = 0x000000;
  constexpr Rgb kWhite = 0xFFFFFF;
  constexpr unsigned kSteps = 16;
  // One of the two has a contrast of at least 4.58 on any fill, so the last step reaches it.
  const Rgb end = Contrast(kBlack, dimmed.fill) >= Contrast(kWhite, dimmed.fill) ? kBlack : kWhite;
  for (unsigned step = 0; step < kSteps; ++step) {
    Rgb text = 0;
    for (const unsigned shift : kChannelShifts) {
      const Rgb from = (dimmed.text >> shift) & kChannel;
      const Rgb to = (end >> shift) & kChannel;
      text |= ((from * (kSteps - step) + to * step) / kSteps) << shift;
    }
    if (Contrast(text, dimmed.fill) >= kTextContrast) {
      return text;
    }
  }
  return end;
}

HighlightPalette::HighlightPalette() {
  for (const Defaults& defaults : kDefaults) {
    on_.at(Index(defaults.category)) = defaults.on;
    light_.at(Index(defaults.category)) = defaults.light;
    dark_.at(Index(defaults.category)) = defaults.dark;
  }
}

ColumnSet HighlightPalette::Requested() const {
  constexpr std::array<std::pair<HighlightCategory, Column>, 5> kReads{{
      {HighlightCategory::kProtected, Column::kProtection},
      {HighlightCategory::kPackaged, Column::kPackage},
      {HighlightCategory::kJob, Column::kJob},
      {HighlightCategory::kService, Column::kServices},
      {HighlightCategory::kOwn, Column::kUser},
  }};
  ColumnSet columns;
  for (const auto& [category, column] : kReads) {
    if (on(category)) {
      columns = columns.With(column);
    }
  }
  return columns;
}

const enrich::PackedSign* PackedSignIn(const enrich::FileFacts* file) {
  if (file == nullptr || !file->packed || !*file->packed) {
    return nullptr;
  }
  const std::optional<enrich::PackedSign>& sign = **file->packed;
  return sign ? &*sign : nullptr;
}

HighlightCategory Classify(const ProcessRow& row, const HighlightInputs& inputs,
                           const HighlightPalette& palette) {
  const auto found = std::ranges::find_if(kHighlightCategories, [&](HighlightCategory category) {
    return palette.on(category) && Belongs(row, inputs, category);
  });
  return found == kHighlightCategories.end() ? HighlightCategory::kNone : *found;
}

const Error* ClassifyError(const ProcessRow& row, const HighlightPalette& palette,
                           const Result<bool>* dot_net, const enrich::FileFacts* file) {
  const ColumnSet read = palette.Requested();
  if (const Error* error = ErrorOf(row.protection); read.Has(Column::kProtection) && error) {
    return error;
  }
  if (palette.on(HighlightCategory::kPacked) && file != nullptr) {
    if (const Error* error = ErrorOf(file->packed)) {
      return error;
    }
  }
  if (const Error* error = ErrorOf(row.package); read.Has(Column::kPackage) && error) {
    return error;
  }
  if (const Error* error = ErrorOf(row.in_job); read.Has(Column::kJob) && error) {
    return error;
  }
  if (const Error* error = ErrorOf(row.services); read.Has(Column::kServices) && error) {
    return error;
  }
  if (palette.on(HighlightCategory::kDotNet) && dot_net != nullptr && !*dot_net) {
    return &dot_net->error();
  }
  const Error* error = ErrorOf(row.user);
  return read.Has(Column::kUser) ? error : nullptr;
}

}  // namespace qi::snapshot
