// ModulesController's part of the file checks: the check a search runs, and Verify Signature on a
// row.

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "qi/controllers/file_facts_tracker.h"
#include "qi/controllers/modules_controller.h"
#include "qi/controllers/signatures_controller.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/services/file_facts_service.h"
#include "qi/services/module_service.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/file_facts_map.h"

namespace qi::controllers {

void ModulesController::SetVerify(bool verify) {
  if (!Enabled(ModuleCommand::kVerify)) {
    return;
  }
  query_.check.reset();
  if (verify) {
    query_.check = services::ModuleCheck{.unverified_only = unverified_only_};
  }
  Publish();
}

void ModulesController::SetUnverifiedOnly(bool unverified_only) {
  if (!Enabled(ModuleCommand::kUnverifiedOnly)) {
    return;
  }
  unverified_only_ = unverified_only;
  query_.check = services::ModuleCheck{.unverified_only = unverified_only_};
  Publish();
}

void ModulesController::SetSignatures(const services::SignatureOptions& options) {
  if (stopped()) {
    return;
  }
  signature_options_ = options;
  // The servers are asked no more: a search that still asks them starts again.
  if (search_ == SearchState::kSearching && searching_.check && searching_.check->asks_servers() &&
      !options.online) {
    const services::ModuleQuery query = searching_;
    StartSearch(query, background_ ? services::Busy::kContinuous : services::Busy::kBusy);
  }
}

services::ModuleQuery ModulesController::WithCheck(services::ModuleQuery query,
                                                   services::Busy busy) const {
  if (query.check && signature_options_) {
    query.check->asked = busy == services::Busy::kBusy;
    const services::SignatureOptions used{.online =
                                              query.check->asked && signature_options_->online};
    query.check->revocation = used.mode();
  }
  return query;
}

void ModulesController::KeepChecked(const services::ModuleQuery& query) {
  if (!checked_) {
    return;
  }
  // A search with a check the user asked for gives every row facts of its own, as new.
  if (query.check && query.check->asked) {
    checked_->Forget([](const FileRow& /*row*/) { return true; });
    return;
  }
  // Only the rows with facts are looked up, through the search's index: a whole-system result has
  // too many rows to read on the UI thread.
  const auto file_at =
      [this](const snapshot::FileRowKey& key) -> std::optional<services::CheckedFile> {
    const std::span<const std::uint32_t> found =
        services::RowsAt(*rows_, by_base_, key.process, key.base);
    return found.empty() ? std::nullopt : std::optional(services::FileOf(rows_->at(found.front())));
  };
  checked_->Forget([&file_at](const FileRow& row) { return file_at(row.key) != row.file; });
  std::vector<FileRow> kept;
  for (const auto& [key, facts] : *checked_->facts()) {
    if (std::optional<services::CheckedFile> file = file_at(key)) {
      kept.push_back({.key = key, .file = *std::move(file)});
    }
  }
  checked_->Recheck();
  checked_->Show(std::move(kept));
}

void ModulesController::VerifySignature(const services::FoundModule& row) {
  if (stopped() || signatures_ == nullptr) {
    return;
  }
  const FileRow checked{.key = {.process = row.row.process, .base = row.row.base},
                        .file = services::FileOf(row)};
  static_cast<void>(signatures_->Verify(
      checked.file, services::FileNameOf(row),
      WhileAlive([this, checked = checked](const services::FileFactsPointer& facts) {
        // A search that completed meanwhile can have another file at the base.
        if (stopped() || !facts ||
            !std::ranges::any_of(
                services::RowsAt(*rows_, by_base_, checked.key.process, checked.key.base),
                [this, &checked](std::uint32_t shown) {
                  return services::FileOf(rows_->at(shown)) == checked.file;
                })) {
          return;
        }
        checked_->Keep(checked, facts);
        Publish();
      })));
}

}  // namespace qi::controllers
