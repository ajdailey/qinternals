#include "qi/etw/session.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"
#include "qi/native/etw_filter_events.h"
#include "qi/native/etw_owners.h"
#include "qi/native/processes.h"
#include "qi/native/system_info.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorAlreadyExists = 183;  // ERROR_ALREADY_EXISTS

}  // namespace

Result<std::optional<Error>> EnableWithStackFilter(
    const native::EtwProvider& provider,
    const std::function<Result<void>(const native::EtwProvider&)>& enable) {
  const Result<void> filtered = enable(provider);
  if (filtered) {
    return std::nullopt;
  }
  if (!provider.stacks || provider.stack_events.empty()) {
    return std::unexpected(filtered.error());
  }
  native::EtwProvider plain = provider;
  plain.stack_events.clear();
  if (const Result<void> enabled = enable(plain); !enabled) {
    return std::unexpected(enabled.error());
  }
  return filtered.error();
}

Result<Session> Session::Start(const SessionSpec& spec, const ProcessKey& owner) {
  const std::wstring name = SessionName(spec.kind, owner);
  const native::EtwSessionSettings settings{
      .mode = spec.mode,
      .buffer_kib = spec.buffer_kib,
      .minimum_buffers = spec.minimum_buffers,
      .maximum_buffers = spec.maximum_buffers,
      .flush_seconds = static_cast<std::uint32_t>(spec.flush_timer.count()),
      .classic_flags = spec.classic_flags};
  Result<native::EtwSession> started = native::StartSession(name, settings);
  if (!started && started.error().code() == kErrorAlreadyExists) {
    if (Result<void> stopped = native::StopSessionByName(name); !stopped) {
      return std::unexpected(stopped.error());
    }
    started = native::StartSession(name, settings);
  }
  if (!started) {
    return std::unexpected(started.error());
  }
  std::vector<native::EtwProvider> providers = spec.providers;
  if (!spec.stacks) {
    for (native::EtwProvider& provider : providers) {
      provider.stacks = false;
    }
  }
  return Session(*std::move(started), std::move(providers));
}

Result<std::optional<Error>> Session::EnableProviders() {
  std::optional<Error> refused;
  for (const native::EtwProvider& provider : providers_) {
    Result<std::optional<Error>> enabled =
        EnableWithStackFilter(provider, [this](const native::EtwProvider& asked) {
          return native::EnableProvider(session_, asked);
        });
    if (!enabled) {
      session_ = native::EtwSession();
      return std::unexpected(enabled.error());
    }
    if (*enabled) {
      refused = *std::move(enabled);
    }
  }
  return refused;
}

Result<void> Session::Flush() const { return native::FlushSession(session_); }

Result<void> Session::EnableFilterEvents() const { return native::EnableFilterEvents(session_); }

Result<native::EtwLosses> Session::Losses() const { return native::QueryLosses(session_); }

Result<native::EtwLosses> Session::Stop() { return session_.Stop(); }

Result<void> Session::StopByName() { return session_.StopByName(); }

Result<ProcessKey> ThisProcessKey() {
  const Result<native::ProcessTimes> times = native::ProcessHandle::Current().Times();
  if (!times) {
    return std::unexpected(times.error());
  }
  return ProcessKey{.pid = native::CurrentProcessId(), .create_time = times->create};
}

}  // namespace qi::etw
