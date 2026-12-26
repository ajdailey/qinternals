#include "qi/capture/header_processes.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "qi/capture/raw_record.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kSystemPid = 4;
constexpr std::array<std::wstring_view, 8> kKindNames{
    L"file operation", L"process start", L"process exit", L"thread start",
    L"thread exit",    L"image load",    L"image unload", L"network"};
constexpr std::size_t kFileKind = 0;
constexpr std::size_t kProcessKind = 1;
constexpr std::size_t kNetworkKind = 7;

[[nodiscard]] std::optional<std::size_t> KindOf(Operation operation) noexcept {
  if (operation >= Operation::kFileCreate && operation < Operation::kRegCreateKey) {
    // The end of an operation names no thread.
    return operation == Operation::kFileOperationEnd ? std::nullopt : std::optional(kFileKind);
  }
  if (operation >= Operation::kProcessStart && operation <= Operation::kImageUnload) {
    return kProcessKind + static_cast<std::size_t>(operation) -
           static_cast<std::size_t>(Operation::kProcessStart);
  }
  if (operation >= Operation::kTcpSend && operation <= Operation::kUdpReceive) {
    return kNetworkKind;
  }
  return std::nullopt;
}

}  // namespace

void HeaderProcesses::Count(const native::EtwEvent& event, const RawRecord& record) noexcept {
  const std::optional<std::size_t> kind = KindOf(record.operation);
  if (!kind) {
    return;
  }
  bool as_named = event.pid == record.pid;
  if (*kind == kFileKind) {
    as_named = event.tid == record.tid;
  } else if (record.operation == Operation::kProcessStart) {
    as_named = event.pid == record.info2;
  }
  Counts& counts = counts_.at(*kind);
  const bool system = event.pid == kSystemPid || event.pid == 0;
  std::atomic<std::uint64_t>& count = as_named ? counts.as_named
                                      : system ? counts.system
                                               : counts.another;
  count.fetch_add(1, std::memory_order_relaxed);
}

std::wstring HeaderProcesses::Text() const {
  static_assert(kKindNames.size() == kKinds);
  std::wstring text;
  for (std::size_t kind = 0; kind < kKinds; ++kind) {
    const Counts& counts = counts_.at(kind);
    const std::uint64_t as_named = counts.as_named.load();
    const std::uint64_t system = counts.system.load();
    const std::uint64_t another = counts.another.load();
    if (as_named + system + another != 0) {
      text += std::format(L"{}{} {}/{}/{}", text.empty() ? L"" : L", ", kKindNames.at(kind),
                          as_named, system, another);
    }
  }
  return text;
}

}  // namespace qi::capture
