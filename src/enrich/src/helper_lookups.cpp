#include "helper_lookups.h"

#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <chrono>
#include <expected>
#include <format>
#include <stop_token>
#include <utility>
#include <variant>

namespace qi::enrich {
namespace {

constexpr std::wstring_view kComponent = L"symbols";
// A timeout after all but this part of the bound is the file's own.
constexpr int kSparePart = 10;

[[nodiscard]] Error Canceled() {
  return Error::Win32(ERROR_CANCELLED, L"symbol lookup: the program is ending");
}

}  // namespace

std::shared_ptr<HelperLookups> HelperLookups::Make(StartSymbolHelper start,
                                                   workers::Workers& workers, LogSink& log,
                                                   const HelperBounds& bounds, HelperClock now) {
  // The constructor is private, so make_shared cannot call it.
  std::unique_ptr<HelperLookups> made(
      new HelperLookups(std::move(start), workers, log, bounds, std::move(now)));
  std::shared_ptr<HelperLookups> lookups = std::move(made);
  workers.AddShutdownStep(workers::Phase::kCancel, L"symbol helper",
                          [lookups] { lookups->Stop(); });
  return lookups;
}

Result<native::FoundSymbol> HelperLookups::Find(const SymbolQuery& query,
                                                std::wstring_view pdb_folder) {
  const native::AwakeTime deadline = now_() + bounds_.lookup;
  const Result<native::SymbolImage> image = native::SymbolImage::Open(query.image);
  if (!image) {
    return std::unexpected(image.error());
  }
  const native::SymbolLookup lookup{.image = &*image, .rva = query.rva, .pdb_folder = pdb_folder};
  Tried tried = Try(lookup, deadline);
  if (tried.retry && GoesOn() && now_() < deadline) {
    log_->Write(LogLevel::kInfo, kComponent,
                tried.result.error().ToString() + L"; the lookup is made again in a new helper");
    tried = Try(lookup, deadline);
  }
  if (!tried.failed) {
    return std::move(tried.result);
  }
  return std::unexpected(Fail(tried, image->key()));
}

HelperLookups::Tried HelperLookups::Try(const native::SymbolLookup& lookup,
                                        native::AwakeTime deadline) {
  const native::SymbolImage& image = *lookup.image;
  const Result<Taken> taken = Take(image);
  if (!taken) {
    return {.result = std::unexpected(taken.error())};
  }
  Slot& slot = SlotOf(image.origin());
  // Also when Ask throws: a reply to its request could still come.
  auto drop = wil::scope_exit([this, &slot]() noexcept { Drop(slot); });
  const native::AwakeTime begin = now_();
  const auto left = std::chrono::floor<std::chrono::milliseconds>(deadline - begin);
  if (left <= std::chrono::milliseconds::zero()) {
    drop.release();
    Release(slot, begin, nullptr);
    return {.result = std::unexpected(
                Error::Win32(ERROR_TIMEOUT, L"symbol helper: not ready within the lookup's time")),
            .failed = true};
  }
  std::expected<native::SymbolReply, native::HelperFailure> reply =
      taken->helper->Ask(lookup, left);
  if (!reply) {
    const native::HelperEnd end = reply.error().end;
    const bool asked = end != native::HelperEnd::kNoRequest;
    const bool timed_out = end == native::HelperEnd::kTimedOut;
    const auto spare = bounds_.lookup / kSparePart;
    return {
        .result = std::unexpected(std::move(reply.error().error)),
        .failed = true,
        .asked = asked,
        .blame = asked && taken->only_this_file && (!timed_out || left >= bounds_.lookup - spare),
        .retry = !timed_out && (!asked || !taken->only_this_file)};
  }
  auto* failure = std::get_if<native::SymbolFailure>(&*reply);
  if (failure != nullptr && failure->no_session) {
    return {.result = std::unexpected(std::move(failure->error)),
            .failed = true,
            .retry = !taken->only_this_file};
  }
  drop.release();
  Release(slot, now_(), &image.key());
  if (failure != nullptr) {
    return {.result = std::unexpected(std::move(failure->error))};
  }
  return {.result = std::get<native::FoundSymbol>(std::move(*reply))};
}

Result<HelperLookups::Taken> HelperLookups::Take(const native::SymbolImage& image) {
  Slot& slot = SlotOf(image.origin());
  Helper made_way;  // Destroyed without the lock.
  {
    const std::scoped_lock lock(mutex_);
    if (stopped_) {
      return std::unexpected(Canceled());
    }
    if (refused_.contains(image.key())) {
      return std::unexpected(
          Error::Win32(ERROR_FILE_CORRUPT,
                       std::format(L"{}: an earlier lookup in this file failed", image.path())));
    }
    if (failures_ >= bounds_.failures) {
      return std::unexpected(Error::Win32(ERROR_IMPLEMENTATION_LIMIT,
                                          L"symbol lookups stopped after too many failed ones"));
    }
    if (slot.helper && alone_next_.contains(image.key()) &&
        (slot.several_files || slot.first_file != image.key())) {
      made_way = std::exchange(slot, {}).helper;
    }
    if (slot.helper) {
      slot.in_use = true;
      slot.several_files = slot.several_files || slot.first_file != image.key();
      return Taken{.helper = slot.helper, .only_this_file = !slot.several_files};
    }
  }
  Result<std::unique_ptr<native::SymbolHelper>> started = start_();
  if (!started) {
    CountEnd();
    log_->Write(LogLevel::kWarn, kComponent,
                L"symbol helper not started: " + started.error().ToString());
    return std::unexpected(started.error());
  }
  Helper helper = *std::move(started);
  const std::scoped_lock lock(mutex_);
  if (stopped_) {
    return std::unexpected(Canceled());
  }
  // First: without it the helper would never end.
  if (!timer_) {
    timer_ = workers_->Every(
        bounds_.look, workers::Pool::kIo, L"symbol helper idle",
        [self = shared_from_this()](const std::stop_token& /*stop*/) { self->EndIdle(); });
  }
  slot = {.helper = helper, .in_use = true, .first_file = image.key()};
  return Taken{.helper = std::move(helper), .only_this_file = true};
}

void HelperLookups::Release(Slot& slot, native::AwakeTime now,
                            const native::FileKey* answered) noexcept {
  const std::scoped_lock lock(mutex_);
  slot.in_use = false;
  slot.last_use = now;
  if (answered != nullptr) {
    alone_next_.erase(*answered);
  }
}

void HelperLookups::Drop(Slot& slot) noexcept {
  Slot ended;  // Destroyed without the lock.
  {
    const std::scoped_lock lock(mutex_);
    ended = std::exchange(slot, {});
  }
  CountEnd();
}

Error HelperLookups::Fail(const Tried& tried, const native::FileKey& file) {
  const Error& failure = tried.result.error();
  {
    const std::scoped_lock lock(mutex_);
    if (stopped_) {
      return Canceled();
    }
    if (tried.blame) {
      refused_.insert(file);
    } else if (tried.asked) {
      alone_next_.insert(file);
    }
  }
  std::wstring line = failure.ToString();
  if (tried.blame) {
    line.append(L"; its file is not read again in this run");
  }
  log_->Write(LogLevel::kWarn, kComponent, line);
  return failure;
}

void HelperLookups::CountEnd() noexcept {
  {
    const std::scoped_lock lock(mutex_);
    if (stopped_ || ++failures_ != bounds_.failures) {
      return;
    }
  }
  log_->Write(LogLevel::kWarn, kComponent,
              L"too many symbol helpers failed: no symbol is looked up again in this run");
}

void HelperLookups::EndIdle() {
  std::array<Helper, 2> ended;  // Destroyed without the lock.
  const std::scoped_lock lock(mutex_);
  const auto end_idle = [this](Slot& slot) -> Helper {
    if (slot.in_use || !slot.helper || now_() - slot.last_use < bounds_.idle) {
      return nullptr;
    }
    return std::exchange(slot, {}).helper;
  };
  ended = {end_idle(system_), end_idle(other_)};
  if (timer_ && !system_.helper && !other_.helper) {
    timer_->Cancel();
    timer_.reset();
  }
}

bool HelperLookups::GoesOn() {
  const std::scoped_lock lock(mutex_);
  return !stopped_ && failures_ < bounds_.failures;
}

void HelperLookups::Stop() noexcept {
  std::array<Helper, 2> ended;
  {
    const std::scoped_lock lock(mutex_);
    stopped_ = true;
    ended = {std::exchange(system_.helper, nullptr), std::exchange(other_.helper, nullptr)};
    timer_.reset();  // Workers has stopped the timer.
  }
  for (const Helper& helper : ended) {
    if (helper) {
      helper->Stop();
    }
  }
}

}  // namespace qi::enrich
