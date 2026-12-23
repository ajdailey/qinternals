#include "qi/names/name_sources.h"

#include <chrono>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/workers/terminable.h"

namespace qi::names {
namespace {

constexpr std::uint32_t kErrorNotSupported = 50;  // ERROR_NOT_SUPPORTED
constexpr std::uint32_t kErrorCancelled = 1223;   // ERROR_CANCELLED
constexpr std::uint32_t kErrorInternal = 1359;    // ERROR_INTERNAL_ERROR

[[nodiscard]] HandleName UnavailableName(const std::wstring& reason) {
  return HandleName{.name = {}, .reason = NameReason::kUnavailable, .detail = reason};
}

}  // namespace

HandleName FailedName(const Error& error) {
  return HandleName{.name = {}, .reason = NameReason::kFailed, .detail = error.ToString()};
}

Result<std::vector<native::ObjectType>> UnavailableTypeSource::Read() {
  return std::unexpected(
      Error::Win32(kErrorNotSupported,
                   std::format(L"object types: unavailable on this Windows build: {}", reason_)));
}

Result<std::wstring> UnavailableDeviceNameFallback::Name() const {
  return std::unexpected(
      Error::Win32(kErrorNotSupported,
                   std::format(L"device names: unavailable on this Windows build: {}", reason_)));
}

HandleName TerminableNameQuery::Query(void* handle) {
  const workers::CallOutcome outcome = worker_->Call(
      [this, handle](workers::InCall& in_call) {
        in_call.Run([this, handle]() noexcept {
          names_->Run(handle);
          if (names_->RefusedByDriver()) {
            devices_->Run(handle);
          }
        });
      },
      deadline_);
  switch (outcome) {
    case workers::CallOutcome::kCompleted: {
      Result<std::wstring> name = names_->Name();
      if (!name && names_->RefusedByDriver()) {
        if (Result<std::wstring> device = devices_->Name()) {
          name = *std::move(device);
        }
      }
      if (!name) {
        return FailedName(name.error());
      }
      return HandleName{.name = *std::move(name), .reason = NameReason::kNone, .detail = {}};
    }
    case workers::CallOutcome::kAbandoned:
      return HandleName{.name = {}, .reason = NameReason::kPendingIo, .detail = {}};
    case workers::CallOutcome::kFailed:
      return FailedName(Error::Win32(kErrorInternal, L"name query failed"));
    case workers::CallOutcome::kStopped:
      break;
  }
  return FailedName(Error::Win32(kErrorCancelled, L"name query: shutting down"));
}

HandleName UnavailableNameQuery::Query(void* /*handle*/) { return UnavailableName(reason_); }

HandleName NtKeyNameQuery::Query(void* key) {
  Result<std::wstring> name = native::QueryKeyName(key);
  if (!name) {
    return FailedName(name.error());
  }
  return HandleName{.name = *std::move(name), .reason = NameReason::kNone, .detail = {}};
}

HandleName UnavailableKeyNameQuery::Query(void* /*key*/) { return UnavailableName(reason_); }

NameSources ChooseNameSources(const native::ProbeReport& report, workers::TerminableWorker& worker,
                              std::optional<std::chrono::milliseconds> deadline) {
  NameSources sources;
  if (std::optional<std::wstring> reason =
          native::UnavailableReason(report, native::kObjectTypesProbe)) {
    sources.types = std::make_unique<UnavailableTypeSource>(std::move(*reason));
  } else {
    sources.types = std::make_unique<NtTypeSource>();
  }
  if (std::optional<std::wstring> reason =
          native::UnavailableReason(report, native::kObjectNameProbe)) {
    sources.names = std::make_unique<UnavailableNameQuery>(std::move(*reason));
  } else {
    std::unique_ptr<DeviceNameFallback> devices;
    if (std::optional<std::wstring> device_reason =
            native::UnavailableReason(report, native::kVolumeNameProbe)) {
      devices = std::make_unique<UnavailableDeviceNameFallback>(std::move(*device_reason));
    } else {
      devices = std::make_unique<NtDeviceNameFallback>();
    }
    sources.names = std::make_unique<TerminableNameQuery>(
        worker, std::make_unique<NtObjectNameCall>(), std::move(devices), deadline);
  }
  if (std::optional<std::wstring> reason =
          native::UnavailableReason(report, native::kKeyNameProbe)) {
    sources.keys = std::make_unique<UnavailableKeyNameQuery>(std::move(*reason));
  } else {
    sources.keys = std::make_unique<NtKeyNameQuery>();
  }
  return sources;
}

}  // namespace qi::names
