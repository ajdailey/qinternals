#include "qi/controllers/process_modules_controller.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/controllers/selection_query.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/services/file_facts_service.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

// The one operation kind.
constexpr std::size_t kQueryKind = 0;
constexpr std::size_t kOperationCount = 1;

struct Rule {
  ProcessModuleCommand command;
  bool (*enabled)(bool stopped);
};

// The enablement table: one rule per command, in ProcessModuleCommand order.
constexpr std::array<Rule, kProcessModuleCommandCount> kRules{{
    {.command = ProcessModuleCommand::kCopyPath, .enabled = [](bool stopped) { return !stopped; }},
}};

[[nodiscard]] FileRow RowOf(const services::FoundModule& module) {
  return {.key = {.process = module.row.process, .base = module.row.base},
          .file = services::FileOf(module)};
}

}  // namespace

ProcessModulesController::ProcessModulesController(services::ModuleService& service,
                                                   services::FileFactsService& files,
                                                   SignaturesController& signatures,
                                                   ProcessModulesView& view)
    : ControllerBase(kOperationCount),
      service_(service),
      view_(view),
      signatures_(signatures),
      files_(files, [this](bool /*packed_changed*/) { Publish(); }) {}

ProcessModulesController::~ProcessModulesController() {
  if (!stopped()) {
    ticket_.Cancel();
  }
}

void ProcessModulesController::Start() { Publish(); }

void ProcessModulesController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  ticket_.Cancel();
  ticket_ = services::Ticket();
  selection_.Stop();
  files_.Stop();
  if (search_ == SearchState::kSearching) {
    search_ = SearchState::kCanceled;
  }
  Publish();
}

void ProcessModulesController::Follow(std::optional<ProcessKey> process, std::uint64_t snapshot,
                                      std::optional<std::uint64_t> virtual_size) {
  if (stopped()) {
    return;
  }
  const SelectionQuery::Followed followed = selection_.Follow(
      {.process = process, .snapshot = snapshot, .mark = virtual_size.value_or(snapshot)});
  if (followed == SelectionQuery::Followed::kNothing) {
    return;
  }
  if (followed == SelectionQuery::Followed::kOtherProcess) {
    ticket_.Cancel();
    ticket_ = services::Ticket();
    static_cast<void>(NextGeneration(kQueryKind));
    ShowNoRows();
  }
  Update();
  Publish();
}

void ProcessModulesController::SetVisible(bool visible) {
  if (stopped() || !selection_.SetVisible(visible)) {
    return;
  }
  visible_ = visible;
  FollowFiles();
  Update();
  Publish();
}

void ProcessModulesController::SetNtPaths(bool nt_paths) {
  if (stopped()) {
    return;
  }
  nt_paths_ = nt_paths;
  Publish();
}

void ProcessModulesController::Update() {
  if (stopped()) {
    return;
  }
  if (const std::optional<ProcessKey> due = selection_.Due()) {
    StartQuery(*due);
  }
}

void ProcessModulesController::StartQuery(const ProcessKey& process) {
  selection_.Starting();
  search_ = SearchState::kSearching;
  failure_.clear();
  const std::uint64_t generation = NextGeneration(kQueryKind);
  ticket_ =
      service_.Search(services::ModuleQuery{.pattern = {},
                                            .regex = false,
                                            .pid = process.pid,
                                            .process = {},
                                            .mapped_views = true,
                                            .relocated_only = false,
                                            .failed_processes = true,
                                            .views_reuse = refresh_interval_},
                      std::nullopt, generation, Enter(kQueryKind, services::Busy::kContinuous), {},
                      WhileAlive([this](std::uint64_t done_generation,
                                        Result<services::ModuleSearchResult> result) {
                        OnDone(done_generation, std::move(result));
                      }));
  selection_.Started();
}

void ProcessModulesController::OnDone(std::uint64_t generation,
                                      Result<services::ModuleSearchResult> result) {
  if (!IsCurrent(kQueryKind, generation)) {
    Publish();  // The background count fell.
    return;
  }
  ticket_ = services::Ticket();
  selection_.Ended();
  if (result) {
    search_ = SearchState::kDone;
    taken_ = result->taken;
    // One PID is one process in a module snapshot: a reuse leaves every row out.
    const std::optional<ProcessKey> process = selection_.queried();
    const bool reused = process && std::ranges::any_of(*result->rows, [&process](const auto& row) {
                          return !SameProcess(row.row.process, *process);
                        });
    found_ = reused ? 0 : result->modules;
    if (reused) {
      Take(std::make_shared<const std::vector<services::FoundModule>>(), {});
    } else {
      Take(result->rows, std::move(result->by_base));
    }
  } else if (result.error().code() == services::kErrorCancelled) {
    search_ = SearchState::kCanceled;
    selection_.Forget();  // Not shown: due again, for Update below.
  } else {
    search_ = SearchState::kFailed;
    failure_ = result.error().ToString();
  }
  Update();  // A canceled query starts again at once.
  Publish();
}

void ProcessModulesController::ShowNoRows() {
  found_ = 0;
  search_ = SearchState::kIdle;
  failure_.clear();
  taken_.reset();
  Take(std::make_shared<const std::vector<services::FoundModule>>(), {});
}

void ProcessModulesController::Take(std::shared_ptr<const std::vector<services::FoundModule>> rows,
                                    std::vector<std::uint32_t> by_base) {
  rows_ = std::move(rows);
  by_base_ = std::move(by_base);
  // Another file at a base, on screen or not, has no facts of the old one; the same path can still
  // name another file, which Recheck finds for the rows on screen.
  files_.Forget([this](const FileRow& row) {
    // The last row at the base, through the search's index.
    const std::span<const std::uint32_t> found =
        services::RowsAt(*rows_, by_base_, row.key.process, row.key.base);
    return found.empty() || services::FileOf(rows_->at(found.back())) != row.file;
  });
  files_.Recheck();
  view_.ShowRows(rows_);
  FollowFiles();
}

void ProcessModulesController::ShowOnScreen(std::size_t first, std::size_t count) {
  if (stopped()) {
    return;
  }
  first_on_screen_ = first;
  on_screen_ = count;
  FollowFiles();
  Publish();
}

void ProcessModulesController::FollowFiles() {
  files_.SetWants({.signature = signature_options_.verify, .mode = signature_options_.mode()});
  files_.SetActive(visible_ && !stopped());
  std::vector<FileRow> rows;
  for (std::size_t i = first_on_screen_; i < first_on_screen_ + on_screen_ && i < rows_->size();
       ++i) {
    rows.push_back(RowOf(rows_->at(i)));
  }
  files_.Show(std::move(rows));
}

void ProcessModulesController::VerifySignature(const services::FoundModule& row) {
  if (stopped()) {
    return;
  }
  const FileRow checked = RowOf(row);
  if (signatures_.Verify(
          checked.file, services::FileNameOf(row),
          WhileAlive([this, checked = checked](const services::FileFactsPointer& facts) {
            // Rows taken meanwhile can have another file at the base.
            if (std::ranges::any_of(
                    services::RowsAt(*rows_, by_base_, checked.key.process, checked.key.base),
                    [this, &checked](std::uint32_t shown) {
                      return services::FileOf(rows_->at(shown)) == checked.file;
                    })) {
              files_.Keep(checked, facts);
            }
            files_.Release();
            Publish();
          }))) {
    files_.Hold(checked.file);  // Its lazy requests are dropped, so it is not read twice.
  }
  Publish();
}

void ProcessModulesController::StopFiles() {
  if (!stopped()) {
    files_.StopAsking();
    Publish();
  }
}

void ProcessModulesController::SetSignatures(const services::SignatureOptions& options) {
  if (stopped()) {
    return;
  }
  if (signature_options_.verify && !options.verify) {
    files_.ForgetSignatures();
  }
  signature_options_ = options;
  FollowFiles();
  Publish();
}

void ProcessModulesController::Publish() {
  ProcessModulesState state;
  state.process = selection_.process();
  state.nt_paths = nt_paths_;
  state.search = search_;
  state.found = found_;
  state.failure = failure_;
  state.taken = taken_;
  state.background_count = background_count();
  state.files = files_.facts();
  state.files_left = files_.left();
  state.files_stopped = files_.stopped();
  state.verify_signatures = signature_options_.verify;
  for (const Rule& rule : kRules) {
    state.enablement.Set(rule.command, rule.enabled(stopped()));
  }
  if (state != published_) {
    published_ = state;
    view_.ShowState(published_);
  }
}

}  // namespace qi::controllers
