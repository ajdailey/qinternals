#pragma once

#include <gtest/gtest.h>
#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/log/log.h"
#include "qi/log/log_files.h"
#include "qi/native/folders.h"
#include "qi/native/threads.h"
#include "qi/workers/workers.h"

namespace qi::log::test_util {

inline constexpr std::chrono::milliseconds kWriteBound{10000};

// `folder` held, for AttachFile; fails the test when it cannot be held.
[[nodiscard]] inline native::HeldDirectory Hold(const std::filesystem::path& folder) {
  Result<native::HeldDirectory> held = native::HeldDirectory::Open(folder.wstring());
  EXPECT_TRUE(held) << held.error().ToString();
  return std::move(held).value();
}

// A Log whose writer runs on a Workers::DedicatedUntilRelease thread, as in the programs. The
// destructor shuts Workers down, which closes the log and stops the writer.
class WrittenLog {
 public:
  explicit WrittenLog(LogConfig config) : log_(std::move(config)), workers_({}, log_) {
    static_cast<void>(workers_.DedicatedUntilRelease(
        L"log", [this](const std::stop_token& stop) { log_.RunWriter(stop); }));
    workers_.AddShutdownStep(workers::Phase::kRelease, L"log", [this] { log_.Close(); });
  }
  WrittenLog(const WrittenLog&) = delete;
  WrittenLog& operator=(const WrittenLog&) = delete;
  WrittenLog(WrittenLog&&) = delete;
  WrittenLog& operator=(WrittenLog&&) = delete;
  ~WrittenLog() { workers_.Shutdown(workers::Trigger::kRunEnd); }

  [[nodiscard]] Log& log() noexcept { return log_; }
  [[nodiscard]] workers::Workers& workers() noexcept { return workers_; }
  // Waits until the writer has written every queued line.
  void Flush() { EXPECT_TRUE(log_.WaitWritten(kWriteBound)); }

 private:
  Log log_;
  workers::Workers workers_;
};

// LogFiles whose files fail or stall each write after `good_writes` writes; the files otherwise
// keep nothing. Open always succeeds and Move always fails.
class FakeLogFiles final : public LogFiles {
 public:
  enum class Mode : std::uint8_t {
    kFail,   // ERROR_DISK_FULL.
    kStall,  // Waits until Release.
    kPark,   // Never returns (child processes).
    // The one after `good_writes` waits until Release, then fails; the later ones succeed.
    kStallThenFail,
  };

  FakeLogFiles(Mode mode, std::size_t good_writes)
      : mode_(mode), good_writes_(good_writes), entered_(Event()), released_(Event()) {}

  [[nodiscard]] Result<std::unique_ptr<LogFile>> Open(const native::HeldDirectory& /*folder*/,
                                                      std::wstring_view /*name*/) override {
    return std::make_unique<File>(*this);
  }
  [[nodiscard]] Result<void> Move(const native::HeldDirectory& /*folder*/, std::wstring_view from,
                                  std::wstring_view /*to*/) override {
    return std::unexpected(Error::Win32(ERROR_SHARING_VIOLATION, std::wstring(from)));
  }

  // Waits until a write has stalled or parked.
  [[nodiscard]] bool WaitStalled() const { return entered_.WaitFor(kWriteBound); }
  void Release() const noexcept { released_.Set(); }
  // The writes so far; read after WrittenLog::Flush.
  [[nodiscard]] std::size_t writes() const noexcept { return writes_; }

 private:
  class File final : public LogFile {
   public:
    explicit File(FakeLogFiles& owner) noexcept : owner_(&owner) {}
    [[nodiscard]] Result<void> Write(std::span<const std::byte> /*bytes*/) override {
      return owner_->OnWrite();
    }
    [[nodiscard]] Result<std::uint64_t> Size() const override { return 0; }

   private:
    FakeLogFiles* owner_;
  };

  // A new event; a failed create is a test failure with its error, then the expected's exception.
  [[nodiscard]] static native::KernelEvent Event() {
    Result<native::KernelEvent> event = native::KernelEvent::Create();
    EXPECT_TRUE(event) << event.error().ToString();
    return std::move(event).value();
  }

  [[nodiscard]] Result<void> OnWrite() {
    if (writes_++ < good_writes_) {
      return {};
    }
    switch (mode_) {
      case Mode::kFail:
        return std::unexpected(Error::Win32(ERROR_DISK_FULL, L"fake WriteFile"));
      case Mode::kStall:
        entered_.Set();
        static_cast<void>(released_.WaitFor(std::nullopt));
        return {};
      case Mode::kPark:
        entered_.Set();
        native::ParkCurrentThread();
      case Mode::kStallThenFail:
        if (writes_ > good_writes_ + 1) {
          return {};
        }
        entered_.Set();
        static_cast<void>(released_.WaitFor(std::nullopt));
        return std::unexpected(Error::Win32(ERROR_DISK_FULL, L"fake WriteFile"));
    }
    return {};
  }

  Mode mode_;
  std::size_t good_writes_;
  std::size_t writes_ = 0;  // The writer thread only.
  native::KernelEvent entered_;
  native::KernelEvent released_;
};

}  // namespace qi::log::test_util
