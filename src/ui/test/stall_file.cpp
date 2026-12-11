#include "stall_file.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/ui/win32_dispatcher.h"

namespace qi::ui::test {
namespace {

constexpr DWORD kMarkMs = 30;
constexpr wchar_t kAsciiLast = 0x7E;

// `name` with every character outside printable ASCII as '?'.
[[nodiscard]] std::string Ascii(std::wstring_view name) {
  std::string text;
  text.reserve(name.size());
  for (const wchar_t c : name) {
    text.push_back(c >= L' ' && c <= kAsciiLast ? static_cast<char>(c) : '?');
  }
  return text;
}

[[nodiscard]] std::string TestName() {
  const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
  if (info == nullptr) {
    return "?";
  }
  return std::format("{}.{}", info->test_suite_name(), info->name());
}

}  // namespace

std::optional<std::filesystem::path> StallFile() {
  const DWORD length = GetEnvironmentVariableW(L"QI_GUI_STALLS", nullptr, 0);
  if (length <= 1) {
    return std::nullopt;
  }
  std::wstring value(length, L'\0');
  const DWORD written = GetEnvironmentVariableW(L"QI_GUI_STALLS", value.data(), length);
  if (written == 0 || written >= length) {
    return std::nullopt;
  }
  value.resize(written);
  return std::filesystem::path(value);
}

ClockMark MarkClock() {
  ClockMark mark{.start = Stall::Clock::now(), .end = {}};
  Sleep(kMarkMs);
  mark.end = Stall::Clock::now();
  return mark;
}

std::int64_t Microseconds(Stall::Clock::time_point time) {
  return std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
}

bool AppendStalls(const std::filesystem::path& file, const ClockMark& mark,
                  const std::vector<Stall>& stalls, const std::vector<GdiDrift>& drifts) {
  const std::string test = TestName();
  const DWORD pid = GetCurrentProcessId();
  const DWORD tid = GetCurrentThreadId();
  std::string lines = std::format("mark\t{}\t{}\t{}\t{}\t{}\n", test, pid, tid,
                                  Microseconds(mark.start), Microseconds(mark.end));
  for (const Stall& stall : stalls) {
    std::string shows;
    for (const Stall::Span& show : stall.shows) {
      shows.append(shows.empty() ? "" : ",")
          .append(std::format("{}-{}", Microseconds(show.first), Microseconds(show.second)));
    }
    lines.append(
        std::format("stall\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", test, pid, tid, Ascii(stall.name),
                    Microseconds(stall.start), Microseconds(stall.end),
                    std::chrono::duration_cast<std::chrono::microseconds>(stall.left_out).count(),
                    shows.empty() ? "-" : shows));
  }
  for (const GdiDrift& drift : drifts) {
    lines.append(std::format("gdi\t{}\t{}\t{}\t{}\t{}\t{}\n", test, pid, tid,
                             Microseconds(drift.guard), Microseconds(drift.reading), drift.delta));
  }
  std::ofstream out(file, std::ios::binary | std::ios::app);
  out << lines;
  out.close();
  return !out.fail();
}

}  // namespace qi::ui::test
