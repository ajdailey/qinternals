#include "endpoint_table_report.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <mutex>
#include <string_view>
#include <utility>

namespace qi::services::detail {
namespace {

constexpr std::wstring_view kComponent = L"network";

[[nodiscard]] const wchar_t* TableName(snapshot::EndpointFamily family) noexcept {
  switch (family) {
    case snapshot::EndpointFamily::kTcp4:
      return L"TCP IPv4";
    case snapshot::EndpointFamily::kTcp6:
      return L"TCP IPv6";
    case snapshot::EndpointFamily::kUdp4:
      return L"UDP IPv4";
    case snapshot::EndpointFamily::kUdp6:
      return L"UDP IPv6";
  }
  return L"endpoint";
}

}  // namespace

void TableReport::NoteTaken(const snapshot::EndpointSnapshot& taken) {
  if (!log_->Enabled(LogLevel::kDebug)) {
    return;
  }
  for (const snapshot::FamilyFailure& failure : taken.failures) {
    log_->Write(LogLevel::kDebug, kComponent,
                std::format(L"the {} endpoint table could not be read: {}",
                            TableName(failure.family), failure.error.ToString()));
  }
}

void TableReport::NoteWatched(const snapshot::EndpointSnapshot& taken) {
  for (std::size_t i = 0; i < snapshot::kEndpointFamilyCount; ++i) {
    const auto family = static_cast<snapshot::EndpointFamily>(i);
    const auto failure =
        std::ranges::find(taken.failures, family, &snapshot::FamilyFailure::family);
    const bool failing = failure != taken.failures.end();
    {
      const std::scoped_lock lock(mutex_);
      if (std::exchange(failing_.at(i), failing) == failing) {
        continue;
      }
    }
    if (failing && log_->Enabled(LogLevel::kWarn)) {
      log_->Write(LogLevel::kWarn, kComponent,
                  std::format(L"the {} endpoint table could not be read: {}", TableName(family),
                              failure->error.ToString()));
    } else if (!failing && log_->Enabled(LogLevel::kInfo)) {
      log_->Write(LogLevel::kInfo, kComponent,
                  std::format(L"the {} endpoint table reads again", TableName(family)));
    }
  }
}

}  // namespace qi::services::detail
