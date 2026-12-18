// The engine under test over the shipped DLLs, and the function of this test executable it names.

#pragma once

#include <gtest/gtest.h>
#include <windows.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <semaphore>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/symbol_engine.h"
#include "qi/native/kits_feedback.h"
#include "qi/native/symbols.h"
#include "qi/native/system_info.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"
#include "qi/workers/workers.h"

// The function the engine names, outside the anonymous namespace so its name is plain.
namespace qi::enrich::symbol_target {

// The constants keep the linker from folding it into an identical function.
__declspec(noinline) inline int NamedFunction(int value) {
  constexpr int kFactor = 7919;
  constexpr int kOffset = 104729;
  volatile int kept = value;
  kept = (kept * kFactor) + kOffset;
  return kept;
}

}  // namespace qi::enrich::symbol_target

namespace qi::enrich {

namespace fs = std::filesystem;
using test_support::ValueOf;

inline constexpr std::chrono::milliseconds kBound{60000};
inline constexpr std::uint32_t kIntoFunction = 2;
inline constexpr std::wstring_view kTargetName = L"qi::enrich::symbol_target::NamedFunction";
// The DLLs a session loads. symsrv.dll is never one, wherever it lies.
inline constexpr std::array<std::wstring_view, 2> kSymbolDlls{native::kDbgHelpFile,
                                                              native::kMsDiaFile};

[[nodiscard]] inline fs::path ProgramFolder() {
  return ValueOf(native::ExecutableFolder()).value_or(std::wstring());
}

[[nodiscard]] inline std::uint64_t BaseOf(HMODULE module) {
  return static_cast<std::uint64_t>(std::bit_cast<std::uintptr_t>(module));
}

// Why there is no engine; code 0 when there is one.
[[nodiscard]] inline Error ReasonOf(const native::SymbolEngineInfo& info) {
  return info.unavailable.value_or(Error::Win32(ERROR_SUCCESS, L""));
}

[[nodiscard]] inline SymbolQuery TargetQuery() {
  const auto address = std::bit_cast<std::uintptr_t>(&symbol_target::NamedFunction);
  return {.image = ValueOf(native::ExecutablePath()).value_or(std::wstring()),
          .rva = static_cast<std::uint32_t>(address - BaseOf(GetModuleHandleW(nullptr))) +
                 kIntoFunction};
}

// Workers and an engine made on this thread; the shutdown comes before the engine's destruction.
class Harness {
 public:
  explicit Harness(const std::wstring& folder, const workers::Config& config = {})
      : Harness(native::SymbolSession::Open(folder, native::QueryKitsFeedback()), config) {}
  explicit Harness(Result<native::SymbolSession> session, const workers::Config& config = {})
      : workers_(config, log_), engine_(MakeSymbolEngine(std::move(session), workers_, log_)) {}
  Harness(const Harness&) = delete;
  Harness& operator=(const Harness&) = delete;
  Harness(Harness&&) = delete;
  Harness& operator=(Harness&&) = delete;
  ~Harness() { workers_.Shutdown(workers::Trigger::kRunEnd); }

  [[nodiscard]] SymbolEngine& engine() { return *engine_; }
  [[nodiscard]] test_support::RecordingLogSink& log() { return log_; }
  [[nodiscard]] workers::Workers& workers() { return workers_; }

  // One Find, waited for; ERROR_TIMEOUT past the bound.
  [[nodiscard]] Result<native::FoundSymbol> Find(SymbolQuery query) {
    struct Answer {
      Result<native::FoundSymbol> result;
      std::binary_semaphore arrived{0};
    };
    const auto answer = std::make_shared<Answer>();
    engine_->Find(std::move(query), [answer](Result<native::FoundSymbol> result) {
      answer->result = std::move(result);
      answer->arrived.release();
    });
    if (!answer->arrived.try_acquire_for(kBound)) {
      return std::unexpected(Error::Win32(ERROR_TIMEOUT, L"no answer within the bound"));
    }
    return answer->result;
  }

 private:
  test_support::RecordingLogSink log_;
  workers::Workers workers_;
  std::unique_ptr<SymbolEngine> engine_;
};

}  // namespace qi::enrich
