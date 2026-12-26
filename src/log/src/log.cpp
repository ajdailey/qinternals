#include "qi/log/log.h"

#include <wil/resource.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <expected>
#include <format>
#include <limits>
#include <span>
#include <utility>

#include "prune.h"
#include "qi/log/line_format.h"
#include "qi/native/console_output.h"
#include "qi/native/files.h"
#include "qi/native/system_info.h"
#include "qi/native/text.h"
#include "qi/native/threads.h"

namespace qi::log {
namespace {

constexpr std::wstring_view kComponent = L"log";
constexpr std::uint32_t kSharingViolation = 32;  // ERROR_SHARING_VIOLATION
constexpr std::uint32_t kBusy = 170;             // ERROR_BUSY

[[nodiscard]] std::uint8_t Rank(LogLevel level) noexcept {
  return static_cast<std::uint8_t>(level);
}

// The calling thread's description, cached once it has one; its id while it has none.
[[nodiscard]] std::wstring ThreadName() {
  thread_local std::wstring cached;
  if (cached.empty()) {
    cached = native::CurrentThreadName();
    if (cached.empty()) {
      return std::to_wstring(native::CurrentThreadId());
    }
  }
  return cached;
}

// `line` cut to kRecentLineLength characters, never inside a surrogate pair.
[[nodiscard]] std::wstring CapLine(const std::wstring& line) {
  if (line.size() <= kRecentLineLength) {
    return line;
  }
  std::size_t length = kRecentLineLength;
  constexpr wchar_t kHighSurrogateFirst = 0xD800;
  constexpr wchar_t kHighSurrogateLast = 0xDBFF;
  const wchar_t last = line.at(length - 1);
  if (last >= kHighSurrogateFirst && last <= kHighSurrogateLast) {
    --length;
  }
  return line.substr(0, length);
}

}  // namespace

// The writer thread's file state; RunWriter's local, touched by no other thread.
struct Log::Writer {
  std::optional<native::HeldDirectory> folder;  // Held while the file is attached.
  std::unique_ptr<LogFile> file;
  // The file's Item::attach. file_state_ and file_path_ are the newest attach's.
  std::uint64_t attach = 0;
  std::wstring name;  // In `folder`.
  std::wstring fallback;
  std::wstring path;  // Of `name`, for the messages.
  std::uint64_t size = 0;
  std::uint64_t roll_at = 0;
  bool roll_warned = false;
  bool pending = true;  // Keep lines until an attach, a discard or a detach.
  std::vector<std::wstring> kept;
  std::size_t kept_characters = 0;
  std::uint64_t kept_dropped = 0;
};

Log::Log(LogConfig config)
    : config_(std::move(config)),
      ring_level_(config_.debug_level.value_or(LogLevel::kInfo)),
      stderr_level_(config_.to_stderr ? std::optional(config_.debug_level.value_or(LogLevel::kWarn))
                                      : std::nullopt),
      file_level_(config_.debug_level == LogLevel::kTrace ? LogLevel::kTrace : LogLevel::kDebug),
      enabled_through_(0) {
  if (!config_.files) {
    config_.files = std::make_shared<NativeLogFiles>();
  }
  const std::scoped_lock lock(mutex_);
  UpdateEnabled();
}

bool Log::Enabled(LogLevel level) const noexcept {
  return Rank(level) <= enabled_through_.load(std::memory_order_relaxed);
}

void Log::Write(LogLevel level, std::wstring_view component, std::wstring_view message) noexcept {
  try {
    if (!Enabled(level)) {
      return;
    }
    const std::wstring line =
        FormatLine(native::LocalTimeNow(), level, ThreadName(), component, message);
    std::shared_ptr<const std::function<void()>> listener;
    Deliver(level, line, listener);
    if (stderr_level_ && level <= *stderr_level_) {
      // Nothing to report to: stderr is where the report would go.
      static_cast<void>(native::WriteStandard(native::StandardStream::kError, line + L"\r\n"));
    }
    if (listener && *listener) {
      (*listener)();
    }
  } catch (...) {
    // Out of memory, or a listener that threw: the line is lost and the caller goes on.
    lost_.fetch_add(1, std::memory_order_relaxed);
  }
}

void Log::Deliver(LogLevel level, const std::wstring& line,
                  std::shared_ptr<const std::function<void()>>& listener) {
  bool queued = false;
  {
    const std::scoped_lock lock(mutex_);
    if (level <= ring_level_) {
      recent_.push_back(CapLine(line));
      if (recent_.size() > kRecentLineCount) {
        recent_.pop_front();
      }
    }
    if (level <= LogLevel::kWarn) {
      warnings_.fetch_add(1, std::memory_order_relaxed);
      listener = listener_;
    }
    if (level <= file_level_ && file_state_ != FileState::kDetached) {
      if (queued_characters_ + line.size() > kQueueCharacters) {
        lost_.fetch_add(1, std::memory_order_relaxed);
      } else {
        queued_characters_ += line.size();
        queue_.push_back(Item{.kind = Item::Kind::kLine, .text = line});
        queued = true;
      }
    }
  }
  if (queued) {
    queued_.notify_one();
  }
}

void Log::Push(Item item) { queue_.push_back(std::move(item)); }

void Log::RunWriter(const std::stop_token& stop) {
  Writer writer;
  std::unique_lock lock(mutex_);
  writer_running_ = true;
  // On any exit, a throw included (the task wrapper then logs it): the file detaches, so lines
  // stop queuing for a writer that is gone, and WaitWritten stops waiting.
  const auto ended = wil::scope_exit([this, &lock, &writer]() noexcept {
    try {
      if (!lock.owns_lock()) {
        lock.lock();
      }
      writer_running_ = false;
      writing_ = false;
      SetFileState(FileState::kDetached);
      queue_.clear();
      queued_characters_ = 0;
      written_.notify_all();
      lock.unlock();
      writer.file.reset();
      writer.folder.reset();
    } catch (...) {
      std::terminate();  // The mutex failed: no thread can log any more.
    }
  });
  for (;;) {
    queued_.wait(lock, stop, [this] { return !queue_.empty(); });
    if (queue_.empty()) {
      return;  // Stop requested with nothing left to write.
    }
    std::deque<Item> batch;
    batch.swap(queue_);
    queued_characters_ = 0;
    writing_ = true;
    lock.unlock();
    std::vector<std::wstring> warnings;
    std::vector<std::wstring> errors;
    for (Item& item : batch) {
      Handle(item, writer, warnings, errors);
    }
    // Logged here, with no lock held: the lines queue for the next batch.
    for (const std::wstring& warning : warnings) {
      Write(LogLevel::kWarn, kComponent, warning);
    }
    for (const std::wstring& error : errors) {
      Write(LogLevel::kError, kComponent, error);
    }
    lock.lock();
    writing_ = false;
    written_.notify_all();
  }
}

void Log::Handle(Item& item, Writer& writer, std::vector<std::wstring>& warnings,
                 std::vector<std::wstring>& errors) {
  switch (item.kind) {
    case Item::Kind::kLine:
      if (writer.file) {
        WriteLine(item.text, writer, warnings, errors);
      } else if (writer.pending) {
        if (writer.kept_characters + item.text.size() <= kPendingCharacters) {
          writer.kept_characters += item.text.size();
          writer.kept.push_back(std::move(item.text));
        } else {
          ++writer.kept_dropped;
        }
      }
      return;
    case Item::Kind::kAttach: {
      writer.folder = std::move(item.folder);
      writer.file = std::move(item.file);
      writer.attach = item.attach;
      writer.name = std::move(item.text);
      writer.path = std::move(item.path);
      writer.fallback = std::move(item.fallback);
      writer.size = writer.file->Size().value_or(0);
      writer.roll_at = config_.roll_bytes;
      writer.roll_warned = false;
      if (writer.size >= writer.roll_at) {
        Roll(writer, warnings, errors);  // A roll that failed in an earlier run.
      }
      std::vector<std::wstring> kept;
      kept.swap(writer.kept);
      if (writer.kept_dropped != 0) {
        warnings.push_back(
            std::format(L"{} lines logged before the debug log file attached were not kept",
                        writer.kept_dropped));
      }
      writer.pending = false;
      writer.kept_characters = 0;
      writer.kept_dropped = 0;
      for (const std::wstring& line : kept) {
        if (writer.file) {
          WriteLine(line, writer, warnings, errors);
        }
      }
      return;
    }
    case Item::Kind::kDiscard:
    case Item::Kind::kDetach:
      writer.file.reset();
      writer.folder.reset();
      writer.pending = false;
      std::vector<std::wstring>().swap(writer.kept);
      writer.kept_characters = 0;
      writer.kept_dropped = 0;
      return;
  }
}

void Log::WriteLine(const std::wstring& line, Writer& writer, std::vector<std::wstring>& warnings,
                    std::vector<std::wstring>& errors) {
  const Result<std::string> bytes =
      native::Utf16ToUtf8(line + L"\r\n", native::InvalidText::kReplace);
  if (!bytes) {
    errors.push_back(
        std::format(L"debug log file: line not written: {}", bytes.error().ToString()));
    return;
  }
  if (const Result<void> written = writer.file->Write(std::as_bytes(std::span(*bytes))); !written) {
    Detach(writer);
    errors.push_back(
        std::format(L"debug log file {} detached: {}", writer.path, written.error().ToString()));
    return;
  }
  writer.size += bytes->size();
  if (writer.size >= writer.roll_at) {
    Roll(writer, warnings, errors);
  }
}

void Log::Roll(Writer& writer, std::vector<std::wstring>& warnings,
               std::vector<std::wstring>& errors) {
  writer.file.reset();
  const native::HeldDirectory& folder = *writer.folder;
  const std::wstring rolled = writer.path + L".1";
  const std::wstring rolled_name = writer.name + L".1";
  const Result<void> moved = config_.files->Move(folder, {.from = writer.name, .to = rolled_name});
  Result<std::unique_ptr<LogFile>> reopened = config_.files->Open(folder, writer.name);
  if (!reopened && reopened.error().code() == kSharingViolation && writer.name != writer.fallback) {
    // Another process took the name while it was closed.
    const std::wstring taken = std::exchange(writer.path, folder.Child(writer.fallback));
    warnings.push_back(
        std::format(L"debug log file {} taken by another process; writing {}", taken, writer.path));
    writer.name = writer.fallback;
    reopened = config_.files->Open(folder, writer.name);
    const std::scoped_lock lock(mutex_);
    if (file_state_ == FileState::kAttached && writer.attach == attaches_) {
      file_path_ = writer.path;
    }
  }
  if (!reopened) {
    Detach(writer);
    errors.push_back(std::format(L"debug log file {} detached: reopen after the roll failed: {}",
                                 writer.path, reopened.error().ToString()));
    return;
  }
  writer.file = *std::move(reopened);
  writer.size = writer.file->Size().value_or(moved ? 0 : writer.size);
  writer.roll_at = writer.size + config_.roll_bytes;
  if (moved) {
    writer.roll_warned = false;
    return;
  }
  if (!writer.roll_warned) {
    writer.roll_warned = true;
    warnings.push_back(std::format(L"debug log file {} not rolled to {}, appending to it: {}",
                                   writer.path, rolled, moved.error().ToString()));
  }
}

void Log::Detach(Writer& writer) {
  writer.file.reset();
  writer.folder.reset();
  const std::scoped_lock lock(mutex_);
  if (writer.attach == attaches_) {
    SetFileState(FileState::kDetached);
  }
}

Result<std::wstring> Log::AttachFile(const native::HeldDirectory& settings_folder,
                                     std::wstring_view program) {
  {
    const std::scoped_lock lock(mutex_);
    if (file_state_ == FileState::kAttached && file_path_) {
      return *file_path_;
    }
    if (attaching_) {
      return std::unexpected(Error::Win32(kBusy, L"attach the debug log file"));
    }
    attaching_ = true;
  }
  const auto done = wil::scope_exit([this]() noexcept {
    const std::scoped_lock lock(mutex_);
    attaching_ = false;
  });
  Result<native::HeldDirectory> logs =
      native::HeldDirectory::CreateOwnerOnly(settings_folder, kLogsFolderName);
  if (!logs) {
    Write(LogLevel::kError, kComponent,
          std::format(L"debug log file not attached: {}", logs.error().ToString()));
    return std::unexpected(logs.error());
  }
  const std::uint32_t self = native::CurrentProcessId();
  for (const std::wstring& line : detail::PruneEndedProcessFiles(*logs)) {
    Write(LogLevel::kDebug, kComponent, line);
  }

  std::wstring name = std::format(L"{}.log", program);
  const std::wstring fallback = std::format(L"{}-{}.log", program, self);
  Result<std::unique_ptr<LogFile>> file = config_.files->Open(*logs, name);
  if (!file && file.error().code() == kSharingViolation) {
    name = fallback;
    file = config_.files->Open(*logs, name);
  }
  if (!file) {
    Write(LogLevel::kError, kComponent,
          std::format(L"debug log file not attached: {}", file.error().ToString()));
    return std::unexpected(file.error());
  }
  std::wstring path = logs->Child(name);
  {
    const std::scoped_lock lock(mutex_);
    Push(Item{.kind = Item::Kind::kAttach,
              .attach = ++attaches_,
              .text = std::move(name),
              .path = path,
              .fallback = fallback,
              .file = *std::move(file),
              .folder = *std::move(logs)});
    file_path_ = path;
    SetFileState(FileState::kAttached);
  }
  queued_.notify_one();
  Write(LogLevel::kInfo, kComponent, std::format(L"debug log file {}", path));
  return path;
}

void Log::DiscardPending() noexcept {
  try {
    {
      const std::scoped_lock lock(mutex_);
      if (file_state_ != FileState::kPending) {
        return;
      }
      SetFileState(FileState::kDetached);
      Push(Item{.kind = Item::Kind::kDiscard});
    }
    queued_.notify_one();
  } catch (...) {
    lost_.fetch_add(1, std::memory_order_relaxed);  // The writer keeps the lines until a detach.
  }
}

void Log::DetachFile() noexcept {
  try {
    {
      const std::scoped_lock lock(mutex_);
      SetFileState(FileState::kDetached);
      Push(Item{.kind = Item::Kind::kDetach});
    }
    queued_.notify_one();
  } catch (...) {
    lost_.fetch_add(1, std::memory_order_relaxed);  // The writer closes the file when it stops.
  }
}

void Log::Close() noexcept { DetachFile(); }

bool Log::WaitWritten(std::chrono::milliseconds bound) {
  std::unique_lock lock(mutex_);
  return written_.wait_for(lock, bound,
                           [this] { return writer_running_ && queue_.empty() && !writing_; });
}

std::optional<std::wstring> Log::FilePath() const {
  const std::scoped_lock lock(mutex_);
  return file_path_;
}

std::vector<std::wstring> Log::RecentLines() const {
  const std::scoped_lock lock(mutex_);
  return {recent_.begin(), recent_.end()};
}

std::uint64_t Log::WarningCount() const noexcept {
  return warnings_.load(std::memory_order_relaxed);
}

std::uint64_t Log::LostLines() const noexcept { return lost_.load(std::memory_order_relaxed); }

void Log::ResetWarnings() noexcept { warnings_.store(0, std::memory_order_relaxed); }

void Log::SetWarningListener(std::function<void()> listener) {
  auto shared = std::make_shared<const std::function<void()>>(std::move(listener));
  const std::scoped_lock lock(mutex_);
  listener_ = std::move(shared);
}

void Log::SetFileState(FileState state) {
  file_state_ = state;
  if (state != FileState::kAttached) {
    file_path_.reset();
  }
  UpdateEnabled();
}

void Log::UpdateEnabled() {
  LogLevel through = ring_level_;
  if (stderr_level_) {
    through = std::max(through, *stderr_level_);
  }
  if (file_state_ != FileState::kDetached) {
    through = std::max(through, file_level_);
  }
  enabled_through_.store(Rank(through), std::memory_order_relaxed);
}

}  // namespace qi::log
