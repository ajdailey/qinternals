// The symbol downloader tests' fakes: a transport the test drives, one answer of Fetch waited for,
// and a downloader with a cache in a temporary folder.

#pragma once

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <semaphore>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "debug_builder.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/symbol_downloader.h"
#include "qi/enrich/symbol_server.h"
#include "qi/native/https_get.h"
#include "qi/pe/debug_info.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"
#include "symbol_engine_fixture.h"

namespace qi::enrich {

using pe::testing::BuildPdb;
using pe::testing::kMockPdbAge;
using pe::testing::kMockPdbGuid;
using Clock = std::chrono::steady_clock;

inline constexpr std::chrono::milliseconds kQuick{3000};
inline constexpr std::wstring_view kServer = L"https://mock-host/symbols";

[[nodiscard]] inline PdbKey MockKey() {
  return KeyOf({.guid = kMockPdbGuid, .age = kMockPdbAge, .name = "mock.pdb"}).value();
}

[[nodiscard]] inline std::vector<std::byte> ReadAll(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::byte> bytes(chars.size());
  for (std::size_t i = 0; i < chars.size(); ++i) {
    bytes.at(i) = static_cast<std::byte>(chars.at(i));
  }
  return bytes;
}

// What the fake transport does, shared with the test.
struct Server {
  enum class Mode : std::uint8_t { kServe, kNotFound, kHang, kFail };

  std::mutex mutex;
  std::condition_variable_any changed;
  Mode mode = Mode::kServe;
  std::vector<std::byte> body;
  std::vector<std::wstring> urls;
  int running = 0;
  int most_running = 0;
  bool release = false;  // Ends a kHang transfer with the body.
  static constexpr std::ptrdiff_t kMaxEntered = 16;
  std::counting_semaphore<kMaxEntered> entered{0};
  std::atomic<int> stopped{0};  // Transfers that ended by a stop request.
};

class FakeTransport final : public SymbolTransport {
 public:
  explicit FakeTransport(std::shared_ptr<Server> server) : server_(std::move(server)) {}

  [[nodiscard]] Result<native::HttpsStatus> Get(const std::wstring& url,
                                                const std::stop_token& stop,
                                                const native::HttpsBodySink& sink) override {
    Server& s = *server_;
    std::unique_lock lock(s.mutex);
    s.urls.push_back(url);
    s.most_running = std::max(s.most_running, ++s.running);
    s.entered.release();
    if (s.mode == Server::Mode::kHang && !s.changed.wait(lock, stop, [&s] { return s.release; })) {
      --s.running;
      ++s.stopped;
      return std::unexpected(Error::Win32(ERROR_CANCELLED, L"mock transfer stopped"));
    }
    --s.running;
    const Server::Mode mode = s.mode;
    const std::vector<std::byte> body = s.body;
    lock.unlock();
    switch (mode) {
      case Server::Mode::kNotFound:
        return native::HttpsStatus::kNotFound;
      case Server::Mode::kFail:
        return std::unexpected(Error::Win32(ERROR_BAD_NET_RESP, L"mock failure"));
      default:
        break;
    }
    // Two parts, as a transfer gives them.
    const std::span<const std::byte> all(body);
    const std::size_t half = all.size() / 2;
    if (Result<void> taken = sink(all.first(half)); !taken) {
      return std::unexpected(taken.error());
    }
    if (Result<void> taken = sink(all.subspan(half)); !taken) {
      return std::unexpected(taken.error());
    }
    return native::HttpsStatus::kOk;
  }

 private:
  std::shared_ptr<Server> server_;
};

// One answer of Fetch, waited for.
struct Answer {
  Result<FetchedPdb> result = std::unexpected(Error::Win32(ERROR_TIMEOUT, L"no answer"));
  std::binary_semaphore arrived{0};

  [[nodiscard]] FetchDone Done() {
    return [this](Result<FetchedPdb> fetched) {
      result = std::move(fetched);
      arrived.release();
    };
  }
  [[nodiscard]] bool Wait(std::chrono::milliseconds bound = kBound) {
    return arrived.try_acquire_for(bound);
  }
};

// A downloader over `transport` with a cache in a temporary folder; the shutdown comes first.
class Downloads {
 public:
  explicit Downloads(std::unique_ptr<SymbolTransport> transport)
      : workers_({}, log_), downloader_(workers_, log_, std::move(transport), {}) {
    downloader_.Configure(config());
  }
  Downloads(const Downloads&) = delete;
  Downloads& operator=(const Downloads&) = delete;
  Downloads(Downloads&&) = delete;
  Downloads& operator=(Downloads&&) = delete;
  ~Downloads() { workers_.Shutdown(workers::Trigger::kRunEnd); }

  [[nodiscard]] SymbolServerConfig config(std::wstring_view server = kServer) const {
    return {.server = std::wstring(server), .cache = (folder_.path() / L"Symbols").wstring()};
  }
  [[nodiscard]] SymbolDownloader& downloader() { return downloader_; }
  [[nodiscard]] workers::Workers& workers() { return workers_; }
  [[nodiscard]] test_support::RecordingLogSink& log() { return log_; }
  [[nodiscard]] fs::path cache() const { return folder_.path() / L"Symbols"; }
  // The files under the cache folder, its folders left out.
  [[nodiscard]] std::vector<fs::path> Files() const {
    std::vector<fs::path> files;
    if (fs::exists(cache())) {
      for (const auto& entry : fs::recursive_directory_iterator(cache())) {
        if (entry.is_regular_file()) {
          files.push_back(entry.path().lexically_relative(cache()));
        }
      }
    }
    return files;
  }

 private:
  test_support::ScopedTempDir folder_;
  test_support::RecordingLogSink log_;
  workers::Workers workers_;
  SymbolDownloader downloader_;
};

[[nodiscard]] inline std::shared_ptr<Server> ServingMockPdb() {
  auto server = std::make_shared<Server>();
  server->body = BuildPdb({});
  return server;
}

}  // namespace qi::enrich
