// Admin lane: needs an elevated token. Each built-in classic layout whose event a live kernel
// session delivers equals TDH's, field by field. The kinds of kCaused, which the test's own actions
// log, must arrive in a built-in version. Printed, not failed: the other built-in kinds that did
// not arrive, and the layout of an arrived kind that has none.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/classic_layouts.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"
#include "qi/native/text.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/test_support/suspended_child.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

// Generous: TDH can take seconds for each kind's first query.
constexpr std::chrono::milliseconds kBound{120000};
constexpr std::chrono::milliseconds kPoll{50};
// The capture's kernel flags, and FILE_IO for the operations' completions.
constexpr std::uint32_t kFlags = classic_flag::kProcess | classic_flag::kRegistry |
                                 classic_flag::kDiskFileIo | classic_flag::kFileIo |
                                 classic_flag::kFileIoInit;

// FileIo's operation end, which the decoder asks for and no layout is built in for.
constexpr std::uint8_t kOperationEnd = 76;

// An event kind in any version.
struct Kind {
  native::Guid provider{};
  std::uint8_t opcode = 0;
};
// What Act logs, at least one kind of each class.
constexpr std::array<Kind, 6> kCaused{{
    {.provider = kFileIoClass, .opcode = file_io::kCreate},
    {.provider = kRegistryClass, .opcode = registry_op::kKcbCreate},
    {.provider = kRegistryClass, .opcode = registry_op::kOpen},
    {.provider = kRegistryClass, .opcode = registry_op::kClose},
    {.provider = kProcessClass, .opcode = process_op::kStart},
    {.provider = kProcessClass, .opcode = process_op::kEnd},
}};

struct Compared {
  std::optional<native::EtwLayout> built_in;
  Result<native::EtwLayout> queried;
};

[[nodiscard]] bool IsOf(const ClassicLayoutKey& key, const Kind& kind) {
  return key.provider == kind.provider && key.opcode == kind.opcode;
}

// Asks TDH once for each arrived kind the capture's kernel decoder reads through a layout.
class ComparingSink final : public native::EtwEventSink {
 public:
  void OnEvent(const native::EtwEvent& event) noexcept override {
    try {
      Compare(event);
    } catch (...) {
      failed_.store(true);
    }
  }
  // An exception ended a comparison.
  [[nodiscard]] bool failed() const noexcept { return failed_.load(); }
  [[nodiscard]] std::map<ClassicLayoutKey, Compared> compared() const {
    const std::scoped_lock lock(mutex_);
    return compared_;
  }
  // Whether every kind of kCaused arrived, in any version.
  [[nodiscard]] bool HasCaused() const {
    const std::scoped_lock lock(mutex_);
    return std::ranges::all_of(kCaused, [this](const Kind& kind) {
      return std::ranges::any_of(compared_,
                                 [&kind](const auto& entry) { return IsOf(entry.first, kind); });
    });
  }

 private:
  void Compare(const native::EtwEvent& event) {
    if (event.id != 0 || !IsRead(event)) {
      return;
    }
    const ClassicLayoutKey key{
        .provider = event.provider, .version = event.version, .opcode = event.opcode};
    {
      const std::scoped_lock lock(mutex_);
      if (compared_.contains(key)) {
        return;
      }
    }
    Compared compared{.built_in = ClassicLayout(event), .queried = native::QueryEventLayout(event)};
    const std::scoped_lock lock(mutex_);
    compared_.emplace(key, std::move(compared));
  }
  // The capture's kernel decoder asks for this kind's layout, whatever its version.
  [[nodiscard]] bool IsRead(const native::EtwEvent& event) const {
    return (event.provider == kFileIoClass && event.opcode == kOperationEnd) ||
           std::ranges::any_of(keys_, [&event](const ClassicLayoutKey& known) {
             return known.provider == event.provider && known.opcode == event.opcode;
           });
  }

  const std::vector<ClassicLayoutKey> keys_ = ClassicLayoutKeys();
  std::atomic<bool> failed_{false};
  mutable std::mutex mutex_;
  std::map<ClassicLayoutKey, Compared> compared_;
};

[[nodiscard]] std::string_view ClassName(const native::Guid& provider) {
  return provider == kFileIoClass ? "FileIo" : provider == kRegistryClass ? "Registry" : "Process";
}

[[nodiscard]] std::string Name(const ClassicLayoutKey& key) {
  return std::format("{} version {} opcode {}", ClassName(key.provider), key.version, key.opcode);
}

// One field a line: name, in type, out type, length, count, and the properties that give them.
[[nodiscard]] std::string Text(const native::EtwLayout& layout) {
  std::string text;
  for (const native::EtwField& field : layout.fields) {
    const Result<std::string> name = native::Utf16ToUtf8(field.name);
    text += std::format("    {} in {} out {} length {} count {}{}{}{}\n", name.value_or("?"),
                        field.in_type, field.out_type, field.length, field.count,
                        field.is_struct ? " struct" : "", field.length_from ? " length_from" : "",
                        field.count_from ? " count_from" : "");
  }
  return text;
}

[[nodiscard]] std::string QueriedText(const Compared& layouts) {
  return layouts.queried ? Text(*layouts.queried) : std::string("    TDH has none\n");
}

// `kind` arrived in a version with a built-in layout; else what arrived instead.
[[nodiscard]] ::testing::AssertionResult ArrivedBuiltIn(
    const std::map<ClassicLayoutKey, Compared>& arrived, const Kind& kind) {
  std::string others;
  for (const auto& [key, layouts] : arrived) {
    if (!IsOf(key, kind)) {
      continue;
    }
    if (layouts.built_in) {
      return ::testing::AssertionSuccess();
    }
    others += std::format("{} arrived, a version without a built-in layout. TDH's:\n{}", Name(key),
                          QueriedText(layouts));
  }
  if (others.empty()) {
    others = std::format("{} opcode {} did not arrive in any version\n", ClassName(kind.provider),
                         kind.opcode);
  }
  return ::testing::AssertionFailure() << others;
}

void Print(const std::string& line) { static_cast<void>(std::fputs(line.c_str(), stderr)); }

// A file created, written, read, listed, renamed and deleted; a registry key created, opened and
// deleted; a process started and ended.
void Act(const std::filesystem::path& directory) {
  const std::filesystem::path file = directory / L"mock.txt";
  const std::filesystem::path renamed = directory / L"mock2.txt";
  std::ofstream(file) << "BLOCKTERM";
  std::string text;
  std::ifstream(file) >> text;
  EXPECT_EQ(text, "BLOCKTERM");
  std::error_code ignored;
  for (const auto& entry : std::filesystem::directory_iterator(directory, ignored)) {
    static_cast<void>(entry.file_size(ignored));
  }
  std::filesystem::rename(file, renamed, ignored);
  std::filesystem::remove(renamed, ignored);
  const std::wstring path =
      std::format(L"Software\\QInternalsTest\\layouts-{}", std::random_device()());
  wil::unique_hkey key;
  EXPECT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE,
                            nullptr, key.put(), nullptr),
            ERROR_SUCCESS);
  key.reset();
  EXPECT_EQ(RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, key.put()), ERROR_SUCCESS);
  key.reset();
  EXPECT_EQ(RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str()), ERROR_SUCCESS);
  test_support::SuspendedChild child;
  EXPECT_TRUE(child.started());
}

TEST(ClassicLayoutsAdminTest, ABuiltInLayoutEqualsTdhs) {
  test_support::RecordingLogSink log(true);
  workers::Workers workers({}, log);
  const test_support::ScopedTempDir directory;
  const Result<ProcessKey> self = ThisProcessKey();
  ASSERT_TRUE(self.has_value());
  const SessionSpec spec{
      .kind = L"layouts", .mode = native::EtwLoggerMode::kSystemLogger, .classic_flags = kFlags};
  Result<Session> session = Session::Start(spec, *self);
  ASSERT_TRUE(session.has_value()) << session.error().ToString();
  const auto sink = std::make_shared<ComparingSink>();
  Result<std::shared_ptr<TraceSource>> source = OpenRealTimeSource(session->name(), sink);
  ASSERT_TRUE(source.has_value()) << source.error().ToString();
  Result<Consumer> consumer =
      Consumer::Start(workers, spec.kind, *std::move(source), [](const Error& /*error*/) {});
  ASSERT_TRUE(consumer.has_value());
  if (const Result<void> filter = session->EnableFilterEvents(); !filter) {
    Print("no filter events on this build\n");
  }
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  Act(directory.path());
  while (!sink->HasCaused() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
    Act(directory.path());
  }
  EXPECT_TRUE(session->Stop().has_value());
  EXPECT_TRUE(consumer->WaitEnded(kBound));  // It has compared every delivered kind.
  EXPECT_FALSE(sink->failed());

  const std::map<ClassicLayoutKey, Compared> arrived = sink->compared();
  std::size_t compared = 0;
  for (const auto& [key, layouts] : arrived) {
    if (!layouts.built_in) {
      Print(std::format("no built-in layout: {}\n{}", Name(key), QueriedText(layouts)));
      continue;
    }
    ++compared;
    if (!layouts.queried) {
      ADD_FAILURE() << Name(key) << ": " << layouts.queried.error().ToString();
      continue;
    }
    EXPECT_EQ(*layouts.built_in, *layouts.queried) << Name(key) << "\n  built-in\n"
                                                   << Text(*layouts.built_in) << "  TDH\n"
                                                   << Text(*layouts.queried);
  }
  for (const ClassicLayoutKey& key : ClassicLayoutKeys()) {
    if (!arrived.contains(key)) {
      Print(std::format("did not arrive: {}\n", Name(key)));
    }
  }
  Print(std::format("built-in layouts compared: {}\n", compared));
  // One built-in layout of each class was compared: the loop above compares every one that arrived.
  for (const Kind& kind : kCaused) {
    EXPECT_TRUE(ArrivedBuiltIn(arrived, kind));
  }
  workers.Shutdown(workers::Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::etw
