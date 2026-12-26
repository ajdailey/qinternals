#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/log/log_files.h"
#include "qi/native/folders.h"

namespace qi::log {

inline constexpr std::size_t kRecentLineCount = 500;
inline constexpr std::size_t kRecentLineLength = 2000;
inline constexpr std::uint64_t kRollBytes = 10ULL * 1024 * 1024;
// Characters the writer's queue holds; a line past it is lost (LostLines).
inline constexpr std::size_t kQueueCharacters = std::size_t{1024} * 1024;
// Characters the writer keeps for the debug log file before it attaches or is discarded.
inline constexpr std::size_t kPendingCharacters = std::size_t{1024} * 1024;
// A file of another process (<program>-<pid>.log) is deleted once that process has ended and the
// file is this old.
inline constexpr int kPruneAgeDays = 7;
// The debug log file's folder, in the settings folder.
inline constexpr std::wstring_view kLogsFolderName = L"logs";

struct LogConfig {
  // -d: the stderr level when to_stderr, the recent-lines level, and the file level when finer
  // than DEBUG.
  std::optional<LogLevel> debug_level{};
  bool to_stderr = false;  // qi.exe: stderr at WARN, or at debug_level.
  std::uint64_t roll_bytes = kRollBytes;
  std::shared_ptr<LogFiles> files{};  // Null: NativeLogFiles.
};

// The application log: the recent-lines ring for Show Log, the WARN marker count, stderr in
// qi.exe, and the debug log file. Write formats the line, fills the ring, writes stderr and
// queues the line for the writer, on the calling thread; it never touches the file or waits on
// the writer. RunWriter, on a thread of its own, writes the queue to the file.
//
// Levels: the ring keeps lines at -d, else INFO; stderr gets lines at -d, else WARN; the file
// gets lines at DEBUG, or TRACE under -d trace. Until AttachFile or DiscardPending, lines at the
// file level are queued and the writer keeps them (kPendingCharacters at most), then writes them
// first when the file attaches.
//
// Writer: the file rolls to <name>.1 once it reaches roll_bytes (close, move, reopen). A move
// that fails (another program holds the file without delete sharing) leaves the file appended to,
// logs one WARN until a move succeeds, and is tried again roll_bytes later or at the next attach.
// A reopen refused for sharing takes <program>-<pid>.log. A failed write or reopen detaches the
// file and logs ERROR. A full queue drops the line and counts it in LostLines.
//
// Locks: mutex_ guards the ring, the queue and the file state and is held for no I/O. The writer
// holds no lock across a file call, so a writer stuck in WriteFile blocks no other thread.
class Log final : public LogSink {
 public:
  explicit Log(LogConfig config);
  Log(const Log&) = delete;
  Log& operator=(const Log&) = delete;
  Log(Log&&) = delete;
  Log& operator=(Log&&) = delete;
  ~Log() override = default;

  [[nodiscard]] bool Enabled(LogLevel level) const noexcept override;
  void Write(LogLevel level, std::wstring_view component,
             std::wstring_view message) noexcept override;

  // The writer: run it on a Workers::DedicatedUntilRelease thread (qi-log), one at a time.
  // Writes the queue until `stop` is requested and the queue is empty, then closes the file.
  void RunWriter(const std::stop_token& stop);

  // Attaches the debug log file in `settings_folder`\logs, created owner-only and held
  // (native::HeldDirectory::CreateOwnerOnly) until the file detaches. The attach, the
  // prune and the roll open, rename and delete through that folder's handle, never by path. The
  // file is <program>.log, or <program>-<pid>.log while another process holds <program>.log, so no
  // two processes write or roll one file. Before the open, deletes each <name>-<pid>.log and
  // <name>-<pid>.log.1 older than kPruneAgeDays whose process has ended. The open runs here; the
  // writer takes the file and the held folder. Returns the file's path; logs ERROR on failure, such
  // as a `logs` folder another account owns; ERROR_BUSY while another attach runs. Blocks: call it
  // from a worker.
  [[nodiscard]] Result<std::wstring> AttachFile(const native::HeldDirectory& settings_folder,
                                                std::wstring_view program);
  // Drops the lines kept for a file that will not attach.
  void DiscardPending() noexcept;
  void DetachFile() noexcept;
  // Detaches the file and drops pending lines; the ring and stderr keep working. The last
  // shutdown step: the writer writes the lines queued before it, then closes the file.
  void Close() noexcept;

  // Waits up to `bound` until the writer has written every queued line; false on timeout or
  // without a writer. For workers and tests, never the UI thread.
  [[nodiscard]] bool WaitWritten(std::chrono::milliseconds bound);

  // The attached file's path.
  [[nodiscard]] std::optional<std::wstring> FilePath() const;
  // The recent lines, oldest first.
  [[nodiscard]] std::vector<std::wstring> RecentLines() const;
  // WARN and ERROR lines since ResetWarnings (Show Log).
  [[nodiscard]] std::uint64_t WarningCount() const noexcept;
  void ResetWarnings() noexcept;
  // Called on the logging thread after each WARN or ERROR line, outside the locks. It must not
  // log at WARN or ERROR. Replaces the previous listener; an empty function removes it.
  void SetWarningListener(std::function<void()> listener);
  // Lines dropped: a full queue, or formatting or delivery that threw.
  [[nodiscard]] std::uint64_t LostLines() const noexcept;

 private:
  enum class FileState : std::uint8_t { kPending, kAttached, kDetached };
  // A queued line or a command to the writer, handled in queue order.
  struct Item {
    enum class Kind : std::uint8_t { kLine, kAttach, kDiscard, kDetach };
    Kind kind = Kind::kLine;
    std::uint64_t attach = 0;  // kAttach: its number, from 1.
    std::wstring text{};       // kLine: the line. kAttach: the file's name.
    std::wstring path{};       // kAttach: the file's path.
    std::wstring fallback{};   // kAttach: <program>-<pid>.log, taken when a reopen is refused.
    std::unique_ptr<LogFile> file{};                // kAttach.
    std::optional<native::HeldDirectory> folder{};  // kAttach: the held logs folder.
  };
  struct Writer;

  void Deliver(LogLevel level, const std::wstring& line,
               std::shared_ptr<const std::function<void()>>& listener);
  void Push(Item item);                // mutex_ held; commands are never dropped.
  void SetFileState(FileState state);  // mutex_ held.
  void UpdateEnabled();                // mutex_ held.
  // Writer thread only.
  void Handle(Item& item, Writer& writer, std::vector<std::wstring>& warnings,
              std::vector<std::wstring>& errors);
  void WriteLine(const std::wstring& line, Writer& writer, std::vector<std::wstring>& warnings,
                 std::vector<std::wstring>& errors);
  void Roll(Writer& writer, std::vector<std::wstring>& warnings, std::vector<std::wstring>& errors);
  // Closes `writer`'s file; the file state stays as it is when a newer attach is queued.
  void Detach(Writer& writer);

  LogConfig config_;
  LogLevel ring_level_;
  std::optional<LogLevel> stderr_level_;
  LogLevel file_level_;
  std::atomic<std::uint8_t> enabled_through_;  // The finest level any output takes, as a number.
  std::atomic<std::uint64_t> warnings_{0};
  std::atomic<std::uint64_t> lost_{0};

  mutable std::mutex mutex_;            // Guards the members below.
  std::condition_variable_any queued_;  // The queue gained an item.
  std::condition_variable written_;     // The writer finished a batch.
  std::deque<std::wstring> recent_;
  std::deque<Item> queue_;
  std::size_t queued_characters_ = 0;
  bool writing_ = false;
  bool writer_running_ = false;
  bool attaching_ = false;
  std::uint64_t attaches_ = 0;  // The newest attach's number.
  FileState file_state_ = FileState::kPending;
  std::optional<std::wstring> file_path_;
  std::shared_ptr<const std::function<void()>> listener_;
};

}  // namespace qi::log
