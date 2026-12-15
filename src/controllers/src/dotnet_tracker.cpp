#include "qi/controllers/dotnet_tracker.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/services/dotnet_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/dotnet.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::controllers {
namespace {

// The one operation kind.
constexpr std::size_t kCheckKind = 0;
constexpr std::size_t kOperationCount = 1;

// What a row shows of `result`: the highlight, or the reason it was not read.
enum class Shown : std::uint8_t { kNothing, kDotNet, kReason };
[[nodiscard]] Shown ShownOf(const Result<bool>* result) {
  if (result == nullptr) {
    return Shown::kNothing;
  }
  if (!*result) {
    return Shown::kReason;
  }
  return **result ? Shown::kDotNet : Shown::kNothing;
}

}  // namespace

DotNetTracker::DotNetTracker(services::DotNetService& service, std::function<void()> changed)
    : ControllerBase(kOperationCount), service_(service), changed_(std::move(changed)) {}

DotNetTracker::~DotNetTracker() {
  if (!stopped()) {
    ticket_.Cancel();
  }
}

void DotNetTracker::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  ticket_.Cancel();
  ticket_ = services::Ticket();
}

void DotNetTracker::Show(std::shared_ptr<const snapshot::ProcessSnapshot> processes,
                         std::vector<ProcessKey> on_screen) {
  if (stopped() || !processes) {
    return;
  }
  const bool another = processes != processes_;
  processes_ = std::move(processes);
  on_screen_ = std::move(on_screen);
  if (another) {
    Forget();
  }
  Update();
}

void DotNetTracker::SetActive(bool active) {
  active_ = active;
  Update();
}

void DotNetTracker::Forget() {
  const auto gone = [this](const auto& entry) { return processes_->Find(entry.first) == nullptr; };
  // The results of the processes forgotten are no change the view shows: their rows left with them.
  if (std::erase_if(checks_, gone) > 0) {
    auto kept = std::make_shared<snapshot::DotNetResults>(*results_);
    std::erase_if(*kept, gone);
    results_ = std::move(kept);
  }
}

bool DotNetTracker::Due(const ProcessKey& process) const {
  const auto check = checks_.find(process);
  if (check == checks_.end()) {
    return true;
  }
  const Result<bool>* result = snapshot::FindDotNet(results_.get(), process);
  if (result != nullptr && *result && **result) {
    return false;
  }
  const std::size_t done = check->second.done;
  return done <= kDotNetRechecks.size() &&
         processes_->taken - check->second.last >= kDotNetRechecks.at(done - 1);
}

void DotNetTracker::Update() {
  if (stopped() || !active_ || checking_ || !processes_) {
    return;
  }
  std::vector<snapshot::DotNetQuery> due;
  for (const ProcessKey& key : on_screen_) {
    const snapshot::ProcessRow* row = processes_->Find(key);
    if (row == nullptr || row->kind != snapshot::RowKind::kProcess || !Due(key)) {
      continue;
    }
    due.push_back({.process = key, .image_path = row->image_path.value_or(std::wstring())});
    if (due.size() == kDotNetBatch) {
      break;
    }
  }
  if (due.empty()) {
    return;
  }
  batch_taken_ = processes_->taken;
  ticket_ = service_.Detect(
      std::move(due), NextGeneration(kCheckKind),
      WhileAlive([this](std::uint64_t generation,
                        const Result<std::shared_ptr<const snapshot::DotNetResults>>& result) {
        OnDone(generation, result);
      }));
  checking_ = true;  // Last: after a throw the next call starts one.
}

void DotNetTracker::OnDone(std::uint64_t generation,
                           const Result<std::shared_ptr<const snapshot::DotNetResults>>& result) {
  if (!IsCurrent(kCheckKind, generation)) {
    return;
  }
  ticket_ = services::Ticket();
  checking_ = false;
  if (!result || !*result) {
    return;  // The task wrapper logged a failure; the next Show checks again.
  }
  bool shown_changed = false;
  auto next = std::make_shared<snapshot::DotNetResults>(*results_);
  for (const auto& [process, dot_net] : **result) {
    if (processes_->Find(process) == nullptr) {
      continue;  // Gone since.
    }
    Check& check = checks_[process];
    ++check.done;
    check.last = batch_taken_;
    const Result<bool>* before = snapshot::FindDotNet(results_.get(), process);
    shown_changed = shown_changed || ShownOf(before) != ShownOf(&dot_net);
    next->insert_or_assign(process, dot_net);
  }
  results_ = std::move(next);
  Update();  // The rest on screen.
  if (shown_changed && changed_) {
    changed_();
  }
}

}  // namespace qi::controllers
