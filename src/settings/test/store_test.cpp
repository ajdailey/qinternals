// Load and save against a portable location in a scoped temp directory: round trip, the
// quarantine of a file that is malformed or over the cap, and a read-only folder.

#include "qi/settings/store.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>
// aclapi.h needs windows.h first.
#include <aclapi.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/test_support/fake_run_user.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::settings {
namespace {

namespace fs = std::filesystem;
using test_support::HandleCountGuard;
using test_support::RecordingLogSink;
using test_support::ScopedTempDir;
using test_support::UnelevatedUser;

[[nodiscard]] std::string ReadAll(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void WriteAll(const fs::path& path, const std::string& text) {
  std::ofstream(path, std::ios::binary) << text;
}

// Denies the current user permission to add files to `folder`, which holds only inherited
// entries, for the life of the object; the destructor sets an empty explicit DACL that inherits
// again.
class ReadOnlyFolder {
 public:
  explicit ReadOnlyFolder(fs::path folder) : folder_(std::move(folder)) { Deny(); }
  ReadOnlyFolder(const ReadOnlyFolder&) = delete;
  ReadOnlyFolder& operator=(const ReadOnlyFolder&) = delete;
  ReadOnlyFolder(ReadOnlyFolder&&) = delete;
  ReadOnlyFolder& operator=(ReadOnlyFolder&&) = delete;
  ~ReadOnlyFolder() {
    try {
      ACL empty{};
      if (InitializeAcl(&empty, sizeof(empty), ACL_REVISION) != 0) {
        Set(&empty, UNPROTECTED_DACL_SECURITY_INFORMATION);
      }
    } catch (...) {
      std::terminate();  // Out of memory while reporting: the test run cannot go on.
    }
  }

 private:
  void Deny() {
    std::wstring trustee = L"CURRENT_USER";
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY;
    access.grfAccessMode = DENY_ACCESS;
    access.grfInheritance = NO_INHERITANCE;
    BuildTrusteeWithNameW(&access.Trustee, trustee.data());
    PACL inherited = nullptr;
    wil::unique_hlocal descriptor;
    ASSERT_EQ(GetNamedSecurityInfoW(folder_.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                    nullptr, nullptr, &inherited, nullptr, descriptor.put()),
              static_cast<DWORD>(ERROR_SUCCESS));
    PACL acl = nullptr;
    ASSERT_EQ(SetEntriesInAclW(1, &access, inherited, &acl), static_cast<DWORD>(ERROR_SUCCESS));
    const wil::unique_hlocal owned(acl);
    Set(acl, 0);
  }

  void Set(PACL acl, SECURITY_INFORMATION extra) {
    std::wstring name = folder_.wstring();
    EXPECT_EQ(SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | extra,
                                    nullptr, nullptr, acl, nullptr),
              static_cast<DWORD>(ERROR_SUCCESS));
  }

  fs::path folder_;
};

// A file at the limit on keys: each change is saved and read back, with one WARN.
TEST(StoreTest, AChangeIsSavedInAFileAtTheLimitOnKeys) {
  const ScopedTempDir dir;
  std::string text;
  for (std::size_t i = 0; i < kMostSettingsKeys; ++i) {
    text += std::format("mock.{}=\n", i);
  }
  WriteAll(dir.path() / L"qinternals.conf", text);
  const PortableLocation location(dir.path().wstring());
  RecordingLogSink log;
  SettingsStore store(location, log);
  const Settings changed = store.Load().WithTheme(ThemeSetting::kDark);
  ASSERT_TRUE(store.Save(changed));
  ASSERT_TRUE(store.Save(changed.WithLogFile(true)));
  EXPECT_EQ(log.Count(L"WARN"), 1U);
  SettingsStore again(location, log);
  const Settings read = again.Load();
  EXPECT_EQ(read.theme(), ThemeSetting::kDark);
  EXPECT_TRUE(read.log_file());
  EXPECT_EQ(read.values().size(), kMostSettingsKeys);
}

// A file of 1 MiB whose one value belongs to a key that is read: a change is saved without it.
TEST(StoreTest, AChangeIsSavedBesideAnOverlongValue) {
  const ScopedTempDir dir;
  const std::string key = "symbols.cache=";
  WriteAll(dir.path() / L"qinternals.conf",
           key + std::string(kSettingsFileCap - key.size() - 1, 'x') + "\n");
  const PortableLocation location(dir.path().wstring());
  RecordingLogSink log;
  SettingsStore store(location, log);
  const Settings changed = store.Load().WithTheme(ThemeSetting::kDark);
  ASSERT_TRUE(changed.Value(kSymbolCacheKey));
  ASSERT_TRUE(store.Save(changed));
  ASSERT_TRUE(store.Save(changed.WithLogFile(true)));
  EXPECT_EQ(log.Count(L"WARN"), 1U);
  SettingsStore again(location, log);
  const Settings read = again.Load();
  EXPECT_EQ(read.theme(), ThemeSetting::kDark);
  EXPECT_TRUE(read.log_file());
  EXPECT_FALSE(read.Value(kSymbolCacheKey));
}

TEST(StoreTest, AMissingFileLoadsDefaultsAndASaveReadsBack) {
  const ScopedTempDir dir;
  const PortableLocation location(dir.path().wstring());
  RecordingLogSink log;
  SettingsStore store(location, log);
  const HandleCountGuard guard;
  EXPECT_EQ(store.Load(), Settings());
  ASSERT_TRUE(store.Save(Settings().WithLogFile(true)));
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
  EXPECT_EQ(ReadAll(dir.path() / L"qinternals.conf"), "version=1\nlog.file=true\n");
  SettingsStore again(location, log);
  EXPECT_TRUE(again.Load().log_file());
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  EXPECT_FALSE(fs::exists(dir.path() / L"qinternals.conf.invalid"));
}

TEST(StoreTest, AnInstalledLocationIsCreatedAtTheFirstSave) {
  const ScopedTempDir dir;
  const ScopedTempDir exe;
  const InstalledLocation location(dir.path().wstring(), exe.path().wstring(), UnelevatedUser());
  RecordingLogSink log;
  SettingsStore store(location, log);
  EXPECT_EQ(store.Load(), Settings());
  EXPECT_FALSE(fs::exists(location.folder()));
  ASSERT_TRUE(store.Save(Settings().WithLogFile(false)));
  EXPECT_TRUE(fs::exists(fs::path(location.folder()) / L"qinternals.conf"));
}

TEST(StoreTest, AMalformedFileIsQuarantinedOnceBeforeTheFirstSave) {
  for (const std::string& bad :
       {std::string("version=1\nnot a line\n"), std::string(kSettingsFileCap + 1, '#')}) {
    const ScopedTempDir dir;
    const fs::path file = dir.path() / L"qinternals.conf";
    WriteAll(file, bad);
    const PortableLocation location(dir.path().wstring());
    RecordingLogSink log;
    SettingsStore store(location, log);
    EXPECT_EQ(store.Load(), Settings());
    EXPECT_EQ(log.Count(L"WARN"), 1U);
    EXPECT_FALSE(fs::exists(dir.path() / L"qinternals.conf.invalid"));
    ASSERT_TRUE(store.Save(Settings().WithLogFile(true)));
    EXPECT_EQ(ReadAll(dir.path() / L"qinternals.conf.invalid"), bad);
    EXPECT_EQ(ReadAll(file), "version=1\nlog.file=true\n");
    // The second save copies nothing: the .invalid file keeps the original.
    ASSERT_TRUE(store.Save(Settings().WithLogFile(false)));
    EXPECT_EQ(ReadAll(dir.path() / L"qinternals.conf.invalid"), bad);
    EXPECT_EQ(log.Count(L"WARN"), 2U);  // The load and the copy.
  }
}

TEST(StoreTest, AReadOnlyFolderDisablesSavingWithOneWarning) {
  const ScopedTempDir dir;
  const fs::path folder = dir.path() / L"app";
  fs::create_directory(folder);
  const PortableLocation location(folder.wstring());
  RecordingLogSink log;
  SettingsStore store(location, log);
  {
    const ReadOnlyFolder read_only(folder);
    EXPECT_FALSE(store.Save(Settings().WithLogFile(true)));
    EXPECT_TRUE(store.saving_disabled());
    EXPECT_FALSE(store.Save(Settings().WithLogFile(true)));
  }
  EXPECT_EQ(log.Count(L"WARN settings saving disabled"), 1U);
  EXPECT_EQ(log.Count(L"ERROR"), 0U);
  EXPECT_FALSE(fs::exists(folder / L"qinternals.conf"));
}

TEST(StoreTest, AFileFromALaterVersionIsNeverOverwritten) {
  const ScopedTempDir dir;
  const fs::path file = dir.path() / L"qinternals.conf";
  WriteAll(file, "version=2\nnew.key=1\n");
  const PortableLocation location(dir.path().wstring());
  RecordingLogSink log;
  SettingsStore store(location, log);
  EXPECT_EQ(store.Load(), Settings());
  EXPECT_TRUE(store.saving_disabled());
  EXPECT_FALSE(store.Save(Settings().WithLogFile(true)));
  EXPECT_FALSE(store.Save(Settings().WithLogFile(true)));
  EXPECT_EQ(ReadAll(file), "version=2\nnew.key=1\n");
  EXPECT_FALSE(fs::exists(dir.path() / L"qinternals.conf.invalid"));
  EXPECT_EQ(log.Count(L"WARN"), 1U);
}

// Another program has the file open, sharing nothing, when the load starts, and closes it after
// `held_for`. The test's clock moves by the load's pauses alone.
struct HeldLoad {
  explicit HeldLoad(std::chrono::milliseconds held_for) {
    WriteAll(dir.path() / L"qinternals.conf", "log.file=true\n");
    wil::unique_hfile holder(CreateFileW((dir.path() / L"qinternals.conf").c_str(), GENERIC_READ, 0,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    EXPECT_TRUE(holder);
    std::chrono::milliseconds waited{0};
    SettingsStore store(location, log,
                        {.now = [&waited] { return std::chrono::steady_clock::time_point(waited); },
                         .pause =
                             [&waited, &holder, held_for](std::chrono::milliseconds time) {
                               waited += time;
                               if (waited >= held_for) {
                                 holder.reset();
                               }
                             }});
    loaded = store.Load();
    holder.reset();
    total = waited;
    disabled = store.saving_disabled();
    saved = store.Save(loaded.WithTheme(ThemeSetting::kDark)).has_value();
  }

  ScopedTempDir dir;
  PortableLocation location{dir.path().wstring()};
  RecordingLogSink log;
  Settings loaded;
  std::chrono::milliseconds total{0};
  bool disabled = false;
  bool saved = false;
};

TEST(StoreTest, AFileHeldForAMomentIsLoadedOnceItIsFree) {
  constexpr std::chrono::milliseconds kHeld{100};
  HeldLoad load(kHeld);
  EXPECT_TRUE(load.loaded.log_file());
  EXPECT_EQ(load.total, kHeld);
  EXPECT_FALSE(load.disabled);
  EXPECT_TRUE(load.saved);
  EXPECT_EQ(load.log.Count(L"WARN"), 0U);
}

// A part of the file that another program locked fails the read itself, not the open.
TEST(StoreTest, AFileLockedForAMomentIsLoadedOnceItIsFree) {
  const ScopedTempDir dir;
  const fs::path path = dir.path() / L"qinternals.conf";
  WriteAll(path, "log.file=true\n");
  const PortableLocation location(dir.path().wstring());
  RecordingLogSink log;
  wil::unique_hfile holder(CreateFileW(path.c_str(), GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(holder);
  OVERLAPPED from_the_start{};
  ASSERT_NE(LockFileEx(holder.get(), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
                       &from_the_start),
            FALSE)
      << GetLastError();
  int pauses = 0;
  SettingsStore store(location, log,
                      {.pause = [&pauses, &holder](std::chrono::milliseconds /*time*/) {
                        ++pauses;
                        holder.reset();
                      }});
  EXPECT_TRUE(store.Load().log_file());
  EXPECT_EQ(pauses, 1);
  EXPECT_FALSE(store.saving_disabled());
  EXPECT_EQ(log.Count(L"WARN"), 0U);
}

TEST(StoreTest, ADetachedSaveOutlivesItsStore) {
  const ScopedTempDir dir;
  RecordingLogSink log;
  auto location = std::make_unique<PortableLocation>(dir.path().wstring());
  auto store = std::make_unique<SettingsStore>(*location, log);
  auto save = store->DetachedSave(Settings().WithLogFile(true));
  EXPECT_FALSE(fs::exists(dir.path() / L"qinternals.conf")) << "nothing is written before the call";
  store.reset();
  location.reset();
  RecordingLogSink own;
  EXPECT_TRUE(save(own));
  EXPECT_EQ(ReadAll(dir.path() / L"qinternals.conf"), "version=1\nlog.file=true\n");
}

TEST(StoreTest, AFileHeldLongerIsKeptAndSavingDisabled) {
  HeldLoad load(std::chrono::hours(1));
  EXPECT_EQ(load.loaded, Settings());
  EXPECT_EQ(load.total, std::chrono::milliseconds(250));
  EXPECT_TRUE(load.disabled);
  EXPECT_FALSE(load.saved);
  EXPECT_EQ(ReadAll(load.dir.path() / L"qinternals.conf"), "log.file=true\n");
  EXPECT_FALSE(fs::exists(load.dir.path() / L"qinternals.conf.invalid"));
  EXPECT_EQ(load.log.Count(L"another program has the file open"), 1U);
  EXPECT_EQ(load.log.Count(L"WARN"), 1U);
}

TEST(StoreTest, AMalformedFileInAReadOnlyFolderDisablesSavingAfterOneError) {
  const ScopedTempDir dir;
  const fs::path folder = dir.path() / L"app";
  fs::create_directory(folder);
  WriteAll(folder / L"qinternals.conf", "not a line\n");
  const PortableLocation location(folder.wstring());
  RecordingLogSink log;
  SettingsStore store(location, log);
  EXPECT_EQ(store.Load(), Settings());
  {
    const ReadOnlyFolder read_only(folder);
    EXPECT_FALSE(store.Save(Settings().WithLogFile(true)));
    EXPECT_TRUE(store.saving_disabled());
    EXPECT_FALSE(store.Save(Settings().WithLogFile(true)));
  }
  EXPECT_EQ(log.Count(L"ERROR"), 1U);
  EXPECT_EQ(ReadAll(folder / L"qinternals.conf"), "not a line\n");
}

TEST(StoreTest, AJunctionAsTheSettingsFolderIsNeitherReadNorWritten) {
  const ScopedTempDir local;
  const ScopedTempDir target;
  WriteAll(target.path() / L"qinternals.conf", "log.file=true\n");
  // mklink /J needs no elevation.
  const std::wstring command =
      std::format(L"cmd.exe /d /c mklink /J \"{}\" \"{}\" >nul",
                  (local.path() / L"QInternals").wstring(), target.path().wstring());
  ASSERT_EQ(_wsystem(command.c_str()), 0);
  const ScopedTempDir exe;
  const InstalledLocation location(local.path().wstring(), exe.path().wstring(), UnelevatedUser());
  RecordingLogSink log;
  SettingsStore store(location, log);
  EXPECT_EQ(store.Load(), Settings());
  EXPECT_TRUE(store.saving_disabled());
  EXPECT_FALSE(store.Save(Settings()));
  EXPECT_EQ(ReadAll(target.path() / L"qinternals.conf"), "log.file=true\n");
  EXPECT_EQ(log.Count(L"WARN"), 1U);
  fs::remove(local.path() / L"QInternals");  // The junction, not its target.
}

// Local application data in the executable's folder, or inside it: nothing is read or written
// there, and saving is disabled with one WARN, as for a junction.
TEST(StoreTest, InstalledModeNeverWritesIntoTheExecutablesFolder) {
  for (const bool inside : {false, true}) {
    const ScopedTempDir exe;
    const fs::path local = inside ? exe.path() / L"profile" : exe.path();
    fs::create_directories(local / L"QInternals");
    WriteAll(local / L"QInternals" / L"qinternals.conf", "log.file=true\n");
    const InstalledLocation location(local.wstring(), exe.path().wstring(), UnelevatedUser());
    RecordingLogSink log;
    SettingsStore store(location, log);
    EXPECT_EQ(store.Load(), Settings());
    EXPECT_TRUE(store.saving_disabled());
    EXPECT_FALSE(store.Save(Settings().WithLogFile(false)));
    EXPECT_FALSE(store.Save(Settings().WithLogFile(false)));
    EXPECT_EQ(ReadAll(local / L"QInternals" / L"qinternals.conf"), "log.file=true\n");
    EXPECT_EQ(log.Count(L"WARN"), 1U);
    EXPECT_EQ(log.Count(L"ERROR"), 0U);
  }
}

// Local application data that is the executable's parent (C:\Program Files for C:\Program
// Files\QInternals): nothing is read or written in the executable's folder, one WARN.
TEST(StoreTest, InstalledModeNeverUsesTheExecutablesFolderAsTheSettingsFolder) {
  const ScopedTempDir root;
  const fs::path exe = root.path() / L"QInternals";
  fs::create_directory(exe);
  const InstalledLocation location(root.path().wstring(), exe.wstring(), UnelevatedUser());
  RecordingLogSink log;
  SettingsStore store(location, log);
  EXPECT_EQ(store.Load(), Settings());
  EXPECT_TRUE(store.saving_disabled());
  EXPECT_FALSE(store.Save(Settings().WithLogFile(true)));
  EXPECT_FALSE(fs::exists(exe / L"qinternals.conf"));
  EXPECT_EQ(log.Count(L"WARN"), 1U);
  EXPECT_EQ(log.Count(L"ERROR"), 0U);
}

// The installed folder missing at Load, then a junction in its place: the first Save is refused
// with one WARN and saving disabled, never one ERROR per save.
TEST(StoreTest, AFolderRefusedAtTheFirstSaveDisablesSavingWithOneWarning) {
  const ScopedTempDir local;
  const ScopedTempDir target;
  const ScopedTempDir exe;
  const InstalledLocation location(local.path().wstring(), exe.path().wstring(), UnelevatedUser());
  RecordingLogSink log;
  SettingsStore store(location, log);
  EXPECT_EQ(store.Load(), Settings());
  EXPECT_FALSE(store.saving_disabled());
  // mklink /J needs no elevation.
  const std::wstring command =
      std::format(L"cmd.exe /d /c mklink /J \"{}\" \"{}\" >nul",
                  (local.path() / L"QInternals").wstring(), target.path().wstring());
  ASSERT_EQ(_wsystem(command.c_str()), 0);
  EXPECT_FALSE(store.Save(Settings()));
  EXPECT_TRUE(store.saving_disabled());
  EXPECT_FALSE(store.Save(Settings()));
  EXPECT_EQ(log.Count(L"WARN"), 1U);
  EXPECT_EQ(log.Count(L"ERROR"), 0U);
  EXPECT_FALSE(fs::exists(target.path() / L"qinternals.conf"));
  fs::remove(local.path() / L"QInternals");  // The junction, not its target.
}

}  // namespace
}  // namespace qi::settings
