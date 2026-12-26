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

constexpr std::uint32_t kErrorNotSupported = 50;         // ERROR_NOT_SUPPORTED
constexpr std::uint32_t kErrorCancelled = 1223;          // ERROR_CANCELLED
constexpr std::uint32_t kErrorInternal = 1359;           // ERROR_INTERNAL_ERROR
constexpr std::uint32_t kErrorNoSystemResources = 1450;  // ERROR_NO_SYSTEM_RESOURCES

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
      [calls = calls_.get(), handle](workers::InCall& in_call) {
        in_call.Run([calls, handle]() noexcept {
          calls->names->Run(handle);
          if (calls->names->RefusedByDriver()) {
            calls->devices->Run(handle);
          }
        });
      },
      deadline_, calls_);
  switch (outcome) {
    case workers::CallOutcome::kCompleted: {
      Result<std::wstring> name = calls_->names->Name();
      if (!name && calls_->names->RefusedByDriver()) {
        if (Result<std::wstring> device = calls_->devices->Name()) {
          name = *std::move(device);
        }
      }
      if (!name) {
        return FailedName(name.error());
      }
      return HandleName{.name = *std::move(name), .reason = NameReason::kNone, .detail = {}};
    }
    case workers::CallOutcome::kAbandoned:
      if (calls_.use_count() > 1) {  // The kernel can still write to them.
        calls_ = std::make_shared<Calls>(make_());
      }
      return HandleName{.name = {}, .reason = NameReason::kPendingIo, .detail = {}};
    case workers::CallOutcome::kFailed:
      return FailedName(Error::Win32(kErrorInternal, L"name query failed"));
    case workers::CallOutcome::kRefused:
      return FailedName(
          Error::Win32(kErrorNoSystemResources, L"name query: too many earlier ones still run"));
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
    sources.names = std::make_unique<TerminableNameQuery>(
        worker,
        [no_devices = native::UnavailableReason(report, native::kVolumeNameProbe)] {
          TerminableNameQuery::Calls calls{.names = std::make_unique<NtObjectNameCall>(),
                                           .devices = nullptr};
          if (no_devices) {
            calls.devices = std::make_unique<UnavailableDeviceNameFallback>(*no_devices);
          } else {
            calls.devices = std::make_unique<NtDeviceNameFallback>();
          }
          return calls;
        },
        deadline);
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
