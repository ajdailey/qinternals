#include "qi/workers/process_reads.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <mutex>
#include <stop_token>
#include <string>
#include <utility>

#include "qi/common/error.h"

namespace qi::workers {
namespace {

constexpr std::uint32_t kErrorNoSystemResources = 1450;  // ERROR_NO_SYSTEM_RESOURCES
constexpr std::uint32_t kErrorInternal = 1359;           // ERROR_INTERNAL_ERROR
constexpr std::uint32_t kErrorCancelled = 1223;          // ERROR_CANCELLED
constexpr std::uint32_t kErrorTimeout = 1460;            // ERROR_TIMEOUT

[[nodiscard]] std::unexpected<Error> Failed(std::uint32_t code, const ProcessKey& process,
                                            const wchar_t* reason) {
  return std::unexpected(
      Error::Win32(code, std::format(L"read of process {}: {}", process.pid, reason)));
}

}  // namespace

bool WasGivenUp(const Error& error) noexcept {
  constexpr std::array kCodes{kErrorTimeout, kErrorCancelled, kErrorNoSystemResources,
                              kErrorInternal};
  return error.kind() == ErrorKind::kWin32 && std::ranges::contains(kCodes, error.code());
}

Result<void> BoundedProcessReads::Run(const ProcessKey& process, Read read,
                                      const std::stop_token& stop) {
  if (stop.stop_requested()) {
    return Failed(kErrorCancelled, process, L"canceled");
  }
  if (Rests(process)) {
    return Failed(kErrorTimeout, process, L"an earlier read of it did not return");
  }
  switch (worker_->CallSteps([&read](const Steps& steps) { read(steps); }, stop)) {
    case CallOutcome::kCompleted:
      return {};
    case CallOutcome::kAbandoned:
      Rest(process);
      return Failed(kErrorTimeout, process, L"it did not return");
    case CallOutcome::kFailed:
      return Failed(kErrorInternal, process, L"it failed");
    case CallOutcome::kRefused:
      return Failed(kErrorNoSystemResources, process, L"too many earlier reads did not return");
    case CallOutcome::kStopped:
      break;
  }
  return Failed(kErrorCancelled, process, L"shutting down");
}

bool BoundedProcessReads::Rests(const ProcessKey& process) {
  const std::scoped_lock lock(mutex_);
  const auto found = resting_.find(process);
  if (found == resting_.end()) {
    return false;
  }
  if (std::chrono::steady_clock::now() < found->second) {
    return true;
  }
  resting_.erase(found);
  return false;
}

void BoundedProcessReads::Rest(const ProcessKey& process) {
  const std::scoped_lock lock(mutex_);
  resting_.insert_or_assign(process, std::chrono::steady_clock::now() + rest_);
  if (resting_.size() > most_resting_) {
    resting_.erase(
        std::ranges::min_element(resting_, {}, [](const auto& one) { return one.second; }));
  }
}

Result<void> DirectProcessReads::Run(const ProcessKey& /*process*/, Read read,
                                     const std::stop_token& /*stop*/) {
  read(native::DirectCalls());
  return {};
}

}  // namespace qi::workers
