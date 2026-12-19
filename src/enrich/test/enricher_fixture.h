// The fixture of the Enricher tests: an Enricher over FakeFiles, and the requests they make.

#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "enricher_fakes.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/signatures.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::enrich::test {

inline constexpr const wchar_t* kPath = LR"(C:\mock\a.dll)";
// A module's file as a check opens it, and the base it is mapped at.
inline constexpr const wchar_t* kMapped = LR"(\\?\GLOBALROOT\Device\MockVolume\a.dll)";
inline constexpr std::uint64_t kBase = 0x10000;

[[nodiscard]] inline FileRequest SignatureOf(
    const std::wstring& path, native::RevocationMode mode = native::RevocationMode::kCacheOnly,
    workers::Priority priority = workers::Priority::kNormal) {
  return {.file = {.path = path},
          .signature = true,
          .version = false,
          .mode = mode,
          .priority = priority};
}

class EnricherTest : public ::testing::Test {
 protected:
  void TearDown() override {
    workers_.Shutdown(workers::Trigger::kRunEnd);
    EXPECT_EQ(log_.Count(L"WARN"), 0U);
  }

  [[nodiscard]] FakeFiles& files() { return *files_; }
  [[nodiscard]] Enricher& enricher() { return enricher_; }
  // The verdict of one request, waited for.
  [[nodiscard]] std::optional<Verdict> Check(const FileRequest& request) {
    Answer answer;
    static_cast<void>(enricher_.Request(request, answer.Done()));
    return answer.WaitVerdict();
  }

 private:
  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  std::shared_ptr<FakeFiles> files_ = std::make_shared<FakeFiles>();
  Enricher enricher_{workers_, files_};
};

}  // namespace qi::enrich::test
