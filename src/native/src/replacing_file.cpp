#include "qi/native/replacing_file.h"

#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <random>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "bounded_open.h"
#include "nt/ntdll.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/folders.h"
#include "replace_tries.h"
#include "restricted_descriptor.h"

namespace qi::native {
namespace {

constexpr std::size_t kFlushBytes = std::size_t{16} << 20;
constexpr int kMostNames = 16;  // Random names tried when one is taken.
constexpr ULONG kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

[[nodiscard]] Error LastError(std::wstring operation) {
  const DWORD code = GetLastError();
  return Error::Win32(code, std::move(operation));
}

[[nodiscard]] Result<void> Flush(HANDLE file, const std::wstring& path) {
  return FlushFileBuffers(file) != FALSE
             ? Result<void>()
             : std::unexpected(LastError(std::format(L"FlushFileBuffers({})", path)));
}

[[nodiscard]] std::wstring TemporaryName(std::wstring_view name) {
  // The system's generator (rand_s), whose values no other process can predict.
  std::random_device random;
  return std::format(L"{}.{:08x}.tmp", name, random());
}

// Whether `full`, a full path, names a device (`\\\\.\\NUL`) or something in one that is not a
// drive.
[[nodiscard]] bool IsDevicePath(std::wstring_view full) noexcept {
  constexpr std::wstring_view kDevices = LR"(\\.\)";
  constexpr std::size_t kColon = kDevices.size() + 1;
  return full.starts_with(kDevices) && full.substr(std::min(kColon, full.size()), 2) != LR"(:\)";
}

// The folder of `full`, a full path, up to the separator before `name`; held, links followed.
[[nodiscard]] Result<wil::unique_hfile> OpenFolderOf(const std::wstring& full,
                                                     std::wstring_view name) {
  const std::wstring path = full.substr(0, full.size() - name.size());
  const auto open = [&path](ACCESS_MASK access) {
    return detail::OpenByPath(path,
                              {.access = access,
                               .share = FILE_SHARE_READ | FILE_SHARE_WRITE,
                               .options = nt::kFileDirectoryFile | nt::kFileOpenForBackupIntent});
  };
  Result<wil::unique_hfile> folder = open(FILE_LIST_DIRECTORY);
  if (!folder && folder.error().code() == ERROR_ACCESS_DENIED) {
    // A folder this user may add files to but not list. This access, too, takes part in the share
    // check, which keeps the folder's name; one for the attributes alone would not. It comes
    // second: it fails while a program has the folder open without sharing write access.
    folder = open(FILE_ADD_FILE);
  }
  if (!folder &&
      (folder.error().code() == ERROR_FILE_NOT_FOUND || folder.error().code() == ERROR_DIRECTORY)) {
    return std::unexpected(Error::Win32(ERROR_PATH_NOT_FOUND, folder.error().operation()));
  }
  return folder;
}

}  // namespace

struct ReplacingFile::State {
  State(wil::unique_hfile held, std::wstring prefix_text, std::wstring_view name_text,
        ReplacingOptions chosen)
      : folder(std::move(held)),
        prefix(std::move(prefix_text)),
        name(name_text),
        options(std::move(chosen)) {}
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  State(State&&) = delete;
  State& operator=(State&&) = delete;
  ~State() {
    if (file && !placed) {
      Delete();
    }
  }

  void Delete() const noexcept {
    try {
      const Result<void> deleted = detail::DeleteByHandle(file.get(), Path(temporary));
      LogSink* const log = options.log;
      if (!deleted && log != nullptr && log->Enabled(LogLevel::kWarn)) {
        log->Write(LogLevel::kWarn, L"native",
                   std::format(L"the temporary file stays: {}", deleted.error().ToString()));
      }
    } catch (...) {
      // No memory for the line.
      return;
    }
  }
  // `entry` of the folder, as the caller named the folder.
  [[nodiscard]] std::wstring Path(std::wstring_view entry) const {
    return std::wstring(prefix).append(entry);
  }
  // The error options.before_step gives `step`.
  [[nodiscard]] std::uint32_t Before(ReplacingStep step) const {
    return options.before_step ? options.before_step(step) : std::uint32_t{ERROR_SUCCESS};
  }
  // `error`, as one of this file.
  [[nodiscard]] std::unexpected<Error> Failed(Error error) const {
    *file_failed = true;
    return std::unexpected(std::move(error));
  }
  // One rename to `to`, a name in the folder. ERROR_SUCCESS or its error.
  [[nodiscard]] std::uint32_t Rename(std::wstring_view to, bool replace) const {
    if (const std::uint32_t failed = Before(ReplacingStep::kRename); failed != ERROR_SUCCESS) {
      return failed;
    }
    return detail::RenameWithin(
        {.file = file.get(), .folder = folder.get(), .name = to, .replace = replace});
  }
  // One rename to the file asked for, over a file there. A file that is in use has an error of its
  // own, which a caller can tell from a folder or file that refuses the user.
  [[nodiscard]] std::uint32_t Replace() const {
    if (const std::uint32_t failed = Before(ReplacingStep::kRename); failed != ERROR_SUCCESS) {
      return failed;
    }
    return detail::RenameWithin({.file = file.get(),
                                 .folder = folder.get(),
                                 .name = name,
                                 .replace = true,
                                 .in_use = ERROR_SHARING_VIOLATION});
  }
  // The file has its last name. The flush writes the rename through; its failure undoes nothing.
  void Placed() noexcept {
    placed = true;
    static_cast<void>(FlushFileBuffers(file.get()));
  }

  wil::unique_hfile folder;
  std::wstring prefix;     // The folder as the caller gave it, up to the name.
  std::wstring name;       // The file asked for.
  std::wstring temporary;  // The name it has until the commit.
  ReplacingOptions options;
  wil::unique_hfile file;
  std::size_t unflushed = 0;  // Bytes written since the last flush.
  bool placed = false;        // The file stays; the destructor deletes it otherwise.
  std::shared_ptr<bool> file_failed = std::make_shared<bool>(false);
};

Result<ReplacingFile> ReplacingFile::Create(const std::wstring& path, ReplacingOptions options) {
  const Result<std::wstring> full = detail::FullPathOf(path);
  if (!full) {
    return std::unexpected(full.error());
  }
  const std::wstring_view name = std::wstring_view(*full).substr(full->find_last_of(L'\\') + 1);
  // Before the folder: a device has none.
  if (IsDevicePath(*full) || !detail::IsPlainName(name)) {
    return std::unexpected(Error::Win32(ERROR_INVALID_NAME, std::format(L"write {}", path)));
  }
  Result<wil::unique_hfile> folder = OpenFolderOf(*full, name);
  if (!folder) {
    return std::unexpected(folder.error());
  }
  std::wstring prefix = (path.ends_with(name) ? path : *full);
  prefix.resize(prefix.size() - name.size());
  return CreateIn(
      std::make_unique<State>(*std::move(folder), std::move(prefix), name, std::move(options)));
}

Result<ReplacingFile> ReplacingFile::Create(const HeldDirectory& folder, std::wstring_view name,
                                            ReplacingOptions options) {
  HANDLE copy = nullptr;
  if (DuplicateHandle(GetCurrentProcess(), detail::HeldDirectoryAccess::HandleOf(folder),
                      GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS) == 0) {
    return std::unexpected(LastError(std::format(L"DuplicateHandle({})", folder.path())));
  }
  wil::unique_hfile held(copy);
  return CreateIn(
      std::make_unique<State>(std::move(held), folder.Child({}), name, std::move(options)));
}

Result<ReplacingFile> ReplacingFile::CreateIn(std::unique_ptr<State> state) {
  const std::wstring path = state->Path(state->name);
  if (!detail::IsPlainName(state->name)) {
    return std::unexpected(Error::Win32(ERROR_INVALID_NAME, std::format(L"write {}", path)));
  }
  wil::unique_hlocal_security_descriptor security;
  if (state->options.readers == Readers::kUserAndAdministrators) {
    Result<wil::unique_hlocal_security_descriptor> restricted =
        detail::RestrictedDescriptorFor(state->folder.get(), state->name, path);
    if (!restricted) {
      return std::unexpected(restricted.error());
    }
    security = *std::move(restricted);
  }
  for (int tried = 1;; ++tried) {
    state->temporary = TemporaryName(state->name);
    // A new file or none: whatever has the name already is neither written nor deleted.
    Result<wil::unique_hfile> file =
        detail::OpenRelative(state->folder.get(), state->temporary, state->Path(state->temporary),
                             {.access = FILE_GENERIC_WRITE | DELETE,
                              .disposition = nt::kFileCreate,
                              .options = nt::kFileNonDirectoryFile,
                              .security = security.get()});
    if (file) {
      state->file = *std::move(file);
      return ReplacingFile(std::move(state));
    }
    if (file.error().code() != ERROR_FILE_EXISTS || tried == kMostNames) {
      return std::unexpected(file.error());
    }
  }
}

ReplacingFile::ReplacingFile(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
ReplacingFile::ReplacingFile(ReplacingFile&& other) noexcept = default;
ReplacingFile& ReplacingFile::operator=(ReplacingFile&& other) noexcept = default;
ReplacingFile::~ReplacingFile() = default;

std::shared_ptr<const bool> ReplacingFile::failed() const noexcept { return state_->file_failed; }

void ReplacingFile::Discard(LogSink& log) noexcept {
  if (state_) {
    state_->options.log = &log;
    state_.reset();
  }
}

Result<void> ReplacingFile::CheckTarget() const {
  const State& state = *state_;
  const std::wstring path = state.Path(state.name);
  {
    const Result<wil::unique_hfile> file =
        detail::OpenRelative(state.folder.get(), state.name, path, {.share = kShareAll});
    FILE_BASIC_INFO info{};
    if (file &&
        GetFileInformationByHandleEx(file->get(), FileBasicInfo, &info, sizeof(info)) != 0) {
      if ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return std::unexpected(Error::Win32(ERROR_DIRECTORY_NOT_SUPPORTED, path));
      }
      if ((info.FileAttributes & FILE_ATTRIBUTE_READONLY) != 0) {
        return std::unexpected(Error::Win32(ERROR_FILE_READ_ONLY, path));
      }
    }
  }
  const std::uint32_t opened = TryWhileInUse({}, [&state, &path]() -> std::uint32_t {
    // No sharing: the rename fails beside any reader, also one that shares delete access. The name
    // itself, as the rename takes it: a link's target is not opened.
    const Result<wil::unique_hfile> file = detail::OpenRelative(
        state.folder.get(), state.name, path, {.access = DELETE, .wait_for_oplock = false});
    return file ? std::uint32_t{ERROR_SUCCESS} : file.error().code();
  });
  if (opened == ERROR_SUCCESS || opened == ERROR_FILE_NOT_FOUND) {
    return {};
  }
  return std::unexpected(Error::Win32(opened, std::format(L"open {}, replace", path)));
}

Result<VolumeSpace> ReplacingFile::Space() const {
  if (state_->options.space) {
    return state_->options.space();
  }
  return detail::FullPathOf(state_->Path(state_->temporary))
      .and_then([](const std::wstring& full) -> Result<VolumeSpace> {
        // As NtPathOf has it, behind the prefix that takes a path of any length.
        constexpr std::wstring_view kPrefix = LR"(\\?\)";
        const std::wstring folder =
            std::wstring(kPrefix)
                .append(detail::NtPathOf(full.substr(0, full.find_last_of(L'\\') + 1)))
                .erase(kPrefix.size(), kPrefix.size());
        ULARGE_INTEGER free{};
        ULARGE_INTEGER total{};
        if (GetDiskFreeSpaceExW(folder.c_str(), &free, &total, nullptr) == FALSE) {
          return std::unexpected(LastError(std::format(L"GetDiskFreeSpaceExW({})", folder)));
        }
        return VolumeSpace{.free = free.QuadPart, .total = total.QuadPart};
      });
}

Result<void> ReplacingFile::Write(std::span<const std::byte> bytes) {
  if (bytes.size() > std::numeric_limits<DWORD>::max()) {
    return std::unexpected(
        Error::Win32(ERROR_FILE_TOO_LARGE, std::format(L"write {}", state_->Path(state_->name))));
  }
  const auto count = static_cast<DWORD>(bytes.size());
  DWORD written = 0;
  if (const std::uint32_t failed = state_->Before(ReplacingStep::kWrite); failed != ERROR_SUCCESS) {
    return state_->Failed(
        Error::Win32(failed, std::format(L"WriteFile({})", state_->Path(state_->temporary))));
  }
  if (count != 0 &&
      WriteFile(state_->file.get(), bytes.data(), count, &written, nullptr) == FALSE) {
    return state_->Failed(
        LastError(std::format(L"WriteFile({})", state_->Path(state_->temporary))));
  }
  if (written != count) {
    return state_->Failed(Error::Win32(
        ERROR_WRITE_FAULT, std::format(L"WriteFile({}): {} of {} bytes",
                                       state_->Path(state_->temporary), written, count)));
  }
  state_->unflushed += count;
  if (state_->unflushed < kFlushBytes) {
    return {};
  }
  state_->unflushed = 0;
  if (const Result<void> flushed = Flush(state_->file.get(), state_->Path(state_->temporary));
      !flushed) {
    return state_->Failed(flushed.error());
  }
  return {};
}

Result<std::unique_ptr<ReplacingFile::State>> ReplacingFile::Finish() {
  std::unique_ptr<State> state = std::move(state_);
  if (const Result<void> flushed = Flush(state->file.get(), state->Path(state->temporary));
      !flushed) {
    return state->Failed(flushed.error());
  }
  return state;
}

Result<void> ReplacingFile::Commit(const std::stop_token& stop) {
  const Result<std::unique_ptr<State>> finished = Finish();
  if (!finished) {
    return std::unexpected(finished.error());
  }
  State& state = **finished;
  const std::uint32_t moved = TryWhileInUse(stop, [&state] { return state.Replace(); });
  if (moved != ERROR_SUCCESS) {
    return state.Failed(Error::Win32(
        moved, std::format(L"rename to {}{}", state.Path(state.name),
                           moved == ERROR_SHARING_VIOLATION ? L": another program has the file open"
                                                            : L"")));
  }
  state.Placed();
  return {};
}

Result<PlacedFile> ReplacingFile::CommitOrKeep(const std::stop_token& stop) {
  const Result<std::unique_ptr<State>> finished = Finish();
  if (!finished) {
    return std::unexpected(finished.error());
  }
  State& state = **finished;
  // MoveOrKeep numbers the name before its extension, so every path it gives has the prefix.
  Result<PlacedFile> put = MoveOrKeep(
      {.temporary = state.Path(state.temporary),
       .move =
           [&state](const std::wstring& to, bool replace) {
             return state.Rename(std::wstring_view(to).substr(state.prefix.size()), replace);
           }},
      state.Path(state.name), stop);
  if (!put) {
    return state.Failed(put.error());
  }
  state.Placed();
  return put;
}

}  // namespace qi::native
