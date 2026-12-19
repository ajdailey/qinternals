// The highlight categories: each from its input, their precedence, the columns they read and the
// default colors' contrast.

#include "qi/snapshot/highlight.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {
namespace {

using enum HighlightCategory;

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr const wchar_t* kOwnSid = L"S-1-5-21-0-0-0-2";

// A row in every category but exiting and new.
[[nodiscard]] ProcessRow EveryState() {
  ProcessRow row;
  row.suspended = true;
  row.protection = native::ProtectionLevel::kAntimalwareLight;
  row.package = std::wstring(L"Mock.Package");
  row.in_job = true;
  row.services = std::vector<std::wstring>{L"mocksvc"};
  row.user = UserAccount{.sid = kOwnSid, .name = {}};
  return row;
}

// Every category on, whatever its default.
[[nodiscard]] HighlightPalette EveryCategory() {
  HighlightPalette palette;
  for (const HighlightCategory category : kHighlightCategories) {
    palette.Switch(category, true);
  }
  return palette;
}

TEST(ProcessHighlightTest, PrecedencePicksOneCategory) {
  const ProcessRow row = EveryState();
  const Result<bool> dot_net = true;
  enrich::FileFacts file;
  file.packed = std::optional(enrich::PackedSign{.section = L"UPX0"});
  HighlightPalette palette = EveryCategory();
  std::vector<HighlightCategory> order;
  for (;;) {
    const HighlightCategory first = Classify(
        row,
        {.is_new = true, .exiting = true, .own_sid = kOwnSid, .dot_net = &dot_net, .file = &file},
        palette);
    if (first == kNone) {
      break;
    }
    order.push_back(first);
    palette.Switch(first, false);  // The next one down shows.
  }
  EXPECT_EQ(order, (std::vector{kExiting, kNew, kSuspended, kProtected, kPacked, kPackaged, kJob,
                                kService, kDotNet, kOwn}));
}

TEST(ProcessHighlightTest, EachCategoryFollowsItsRowState) {
  const HighlightPalette palette = EveryCategory();
  const HighlightInputs inputs{.is_new = false, .exiting = false, .own_sid = kOwnSid};
  const auto classify = [&](const ProcessRow& row) { return Classify(row, inputs, palette); };
  ProcessRow row;
  EXPECT_EQ(classify(row), kNone) << "every value unknown";
  // Every value read, and none of them in its category.
  row.suspended = false;
  row.protection = native::ProtectionLevel::kNone;
  row.package = std::wstring();
  row.in_job = false;
  row.services = std::vector<std::wstring>();
  row.user = UserAccount{.sid = L"S-1-5-18", .name = {}};
  EXPECT_EQ(classify(row), kNone);
  EXPECT_EQ(ClassifyError(row, palette), nullptr);
  const auto one = [&](auto set) {
    ProcessRow changed = row;
    set(changed);
    return classify(changed);
  };
  EXPECT_EQ(one([](ProcessRow& r) { r.suspended = true; }), kSuspended);
  EXPECT_EQ(one([](ProcessRow& r) { r.protection = native::ProtectionLevel::kWinTcbLight; }),
            kProtected);
  EXPECT_EQ(one([](ProcessRow& r) { r.package = std::wstring(L"Mock.Package"); }), kPackaged);
  EXPECT_EQ(one([](ProcessRow& r) { r.in_job = true; }), kJob);
  EXPECT_EQ(one([](ProcessRow& r) { r.services = std::vector<std::wstring>{L"mocksvc"}; }),
            kService);
  EXPECT_EQ(one([](ProcessRow& r) { r.user = UserAccount{.sid = kOwnSid, .name = {}}; }), kOwn);

  // With every query failed the row has no category, and the first failure is its reason.
  const auto failed = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock open"));
  ProcessRow denied;
  denied.protection = failed;
  denied.package = failed;
  denied.in_job = failed;
  denied.services = failed;
  denied.user = failed;
  EXPECT_EQ(classify(denied), kNone);
  const Error* error = ClassifyError(denied, palette);
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code(), kErrorAccessDenied);

  // An own SID that could not be read matches no row.
  ProcessRow unread;
  unread.user = UserAccount{};
  EXPECT_EQ(Classify(unread, {}, palette), kNone);
}

// Only evidence of .NET puts a row in the category: without any, unchecked or unreadable, it has
// none, and the failed check is the row's reason while the category is on.
TEST(ProcessHighlightTest, DotNetFollowsTheCheck) {
  HighlightPalette palette = EveryCategory();
  const ProcessRow row;
  const auto classify = [&](const Result<bool>* dot_net) {
    return Classify(row, {.is_new = false, .exiting = false, .own_sid = {}, .dot_net = dot_net},
                    palette);
  };
  const Result<bool> found = true;
  const Result<bool> none = false;
  const Result<bool> refused =
      std::unexpected(Error::Win32(kErrorAccessDenied, L"mock PROCESS_VM_READ"));
  EXPECT_EQ(classify(nullptr), kNone);
  EXPECT_EQ(classify(&found), kDotNet);
  EXPECT_EQ(classify(&none), kNone);
  EXPECT_EQ(classify(&refused), kNone);
  EXPECT_EQ(ClassifyError(row, palette, &none), nullptr);
  EXPECT_EQ(ClassifyError(row, palette, nullptr), nullptr);
  const Error* reason = ClassifyError(row, palette, &refused);
  ASSERT_NE(reason, nullptr);
  EXPECT_EQ(reason->code(), kErrorAccessDenied);
  palette.Switch(kDotNet, false);
  EXPECT_EQ(classify(&found), kNone);
  EXPECT_EQ(ClassifyError(row, palette, &refused), nullptr);
}

// Only a sign that was found puts a row in the category; a file that could not be read gives the
// reason.
TEST(ProcessHighlightTest, PackedFollowsTheSignOfTheFile) {
  HighlightPalette palette = EveryCategory();
  const ProcessRow row;
  const auto classify = [&](const enrich::FileFacts* file) {
    return Classify(row, {.own_sid = {}, .file = file}, palette);
  };
  enrich::FileFacts facts;
  EXPECT_EQ(classify(nullptr), kNone);
  EXPECT_EQ(classify(&facts), kNone) << "not checked";
  facts.packed = std::optional<enrich::PackedSign>();
  EXPECT_EQ(classify(&facts), kNone);
  facts.packed = std::optional(enrich::PackedSign{.section = L"UPX0"});
  EXPECT_EQ(classify(&facts), kPacked);
  EXPECT_EQ(ClassifyError(row, palette, nullptr, &facts), nullptr);
  facts.packed = std::unexpected(Error::Win32(kErrorAccessDenied, L"mock read"));
  EXPECT_EQ(classify(&facts), kNone);
  ASSERT_NE(ClassifyError(row, palette, nullptr, &facts), nullptr);
  EXPECT_EQ(ClassifyError(row, palette, nullptr, &facts)->code(), kErrorAccessDenied);
  palette.Switch(kPacked, false);
  EXPECT_EQ(ClassifyError(row, palette, nullptr, &facts), nullptr);
}

TEST(ProcessHighlightTest, ACategorySwitchedOffReadsNothing) {
  HighlightPalette palette = EveryCategory();
  EXPECT_EQ(palette.Requested(), ColumnSet()
                                     .With(Column::kProtection)
                                     .With(Column::kPackage)
                                     .With(Column::kJob)
                                     .With(Column::kServices)
                                     .With(Column::kUser));
  palette.Switch(kService, false);
  EXPECT_FALSE(palette.Requested().Has(Column::kServices));
  for (const HighlightCategory category : kHighlightCategories) {
    palette.Switch(category, false);
  }
  EXPECT_TRUE(palette.Requested().empty());
}

TEST(HighlightPaletteTest, DefaultColorsMeetTextContrast) {
  constexpr double kMinimum = kTextContrast;
  constexpr Rgb kLightText = 0x000000;
  constexpr Rgb kDarkText = 0xE6E6E6;  // The Dark palette's text (ui, theme.cpp).
  constexpr Rgb kWhite = 0xFFFFFF;
  EXPECT_NEAR(Contrast(kLightText, kWhite), 21.0, 0.001);
  EXPECT_EQ(Contrast(kWhite, kLightText), Contrast(kLightText, kWhite));
  const HighlightPalette palette;
  for (const HighlightCategory category : kHighlightCategories) {
    EXPECT_GE(Contrast(palette.color(category, false), kLightText), kMinimum)
        << static_cast<int>(category);
    EXPECT_GE(Contrast(palette.color(category, true), kDarkText), kMinimum)
        << static_cast<int>(category);
  }
}

// The gray of a dimmed row over every default fill, the list's color and the heatmap's top, per
// theme, and over every fill a user can choose (a coarse grid of them).
TEST(HighlightPaletteTest, DimmedTextMeetsTextContrast) {
  struct Theme {
    bool dark = false;
    Rgb dim = 0;
    Rgb field = 0;
    Rgb heat = 0;
  };
  // The ui palettes (theme.cpp); Light's gray and field are Windows' default system colors.
  constexpr std::array<Theme, 2> kThemes{
      {{.dark = false, .dim = 0x6D6D6D, .field = 0xFFFFFF, .heat = 0xFF9A5C},
       {.dark = true, .dim = 0xA0A0A0, .field = 0x2B2B2B, .heat = 0x8A3A1E}}};
  constexpr Rgb kChannelStep = 0x33;
  constexpr Rgb kFull = 0xFF;
  constexpr unsigned kRed = 16;
  constexpr unsigned kGreen = 8;
  const HighlightPalette palette;
  for (const Theme& theme : kThemes) {
    EXPECT_EQ(DimmedText({.text = theme.dim, .fill = theme.field}), theme.dim) << "enough as it is";
    std::vector<Rgb> fills{theme.heat};
    for (const HighlightCategory category : kHighlightCategories) {
      fills.push_back(palette.color(category, theme.dark));
    }
    for (Rgb red = 0; red <= kFull; red += kChannelStep) {
      for (Rgb green = 0; green <= kFull; green += kChannelStep) {
        for (Rgb blue = 0; blue <= kFull; blue += kChannelStep) {
          fills.push_back((red << kRed) | (green << kGreen) | blue);
        }
      }
    }
    for (const Rgb fill : fills) {
      EXPECT_GE(Contrast(DimmedText({.text = theme.dim, .fill = fill}), fill), kTextContrast)
          << fill;
    }
  }
}

}  // namespace
}  // namespace qi::snapshot
