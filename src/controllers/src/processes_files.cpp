// ProcessesController's part of the file checks: which rows' files are read for the file columns
// and the packed highlight, when a sort by such a column moves the rows, and Verify Signature.

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/controllers/file_facts_tracker.h"
#include "qi/controllers/notice.h"
#include "qi/controllers/processes_controller.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/services/file_facts_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::controllers {
namespace {

// `process`'s row with its file: its image, read again at each check; without a file when the
// snapshot did not read the image path or there is none.
[[nodiscard]] FileRow RowOf(const snapshot::ProcessRow& process) {
  return {.key = {.process = process.key}, .file = FileOf(process)};
}

}  // namespace

services::CheckedFile FileOf(const snapshot::ProcessRow& process) {
  if (!process.image_path || !*process.image_path || (*process.image_path)->empty()) {
    return {};
  }
  return {.path = **process.image_path, .process = process.key};
}

bool ProcessesController::SortsByFile() const {
  const snapshot::FileNeeds needs = snapshot::FileNeedsOf(choice_.order.column);
  return choice_.order.layout == snapshot::ProcessLayout::kFlat &&
         (needs.version || (needs.signature && signature_options_.verify));
}

void ProcessesController::FollowFiles() {
  const snapshot::FileNeeds needs = choice_.columns.Files();
  files_.SetWants({.signature = needs.signature && signature_options_.verify,
                   .version = needs.version,
                   .packed = choice_.highlights.on(snapshot::HighlightCategory::kPacked),
                   .mode = signature_options_.mode()});
  files_.SetActive(visible_ && !minimized_ && !stopped());
  if (!shown_) {
    return;
  }
  // An exiting row shows, from marked_against_, until the next pair: its facts stay, unasked.
  files_.Forget([this](const FileRow& row) {
    return shown_->Find(row.key.process) == nullptr &&
           (!marked_against_ || marked_against_->Find(row.key.process) == nullptr);
  });
  std::vector<FileRow> rows;
  for (const ProcessKey& key : on_screen_) {
    if (const snapshot::ProcessRow* process = shown_->Find(key)) {
      rows.push_back(RowOf(*process));
    }
  }
  if (SortsByFile()) {
    const std::set<ProcessKey> first(on_screen_.begin(), on_screen_.end());
    for (const snapshot::ProcessRow& process : shown_->rows) {
      if (!first.contains(process.key)) {
        rows.push_back(RowOf(process));
      }
    }
  }
  files_.Show(std::move(rows));
}

void ProcessesController::OnFiles(bool packed_changed) {
  if (stopped()) {
    return;
  }
  // The last answer of a sort moves the rows, once.
  const bool sorted = SortsByFile() && files_.left() == 0 && sort_files_ != files_.facts();
  if (sorted || (packed_changed && choice_.highlights.on(snapshot::HighlightCategory::kPacked))) {
    RequestArrangement(services::Busy::kContinuous);
  }
  Publish();
}

const std::shared_ptr<const snapshot::FileFactsMap>& ProcessesController::SortFiles() {
  if (std::exchange(sort_chosen_, false) || files_.left() == 0) {
    sort_files_ = files_.facts();
  }
  return sort_files_;
}

void ProcessesController::NotifySortReads() {
  files_.AskAgain();
  if (SortsByFile() && files_.left() > 0) {
    notices_.Notify(snapshot::FileNeedsOf(choice_.order.column).signature
                        ? NoticeKind::kSortChecksSignatures
                        : NoticeKind::kSortReadsFiles,
                    std::to_wstring(files_.left()), false);
  }
}

void ProcessesController::VerifySignature(const snapshot::ProcessRow& process) {
  if (stopped()) {
    return;
  }
  const FileRow checked = RowOf(process);
  // An exiting row checks too: its check reports that the process is gone.
  if (signatures_.Verify(
          checked.file, process.name,
          WhileAlive([this, checked = checked](const services::FileFactsPointer& facts) {
            files_.Keep(checked, facts);
            files_.Release();
            OnFiles(false);
          }))) {
    files_.Hold(checked.file);  // Its lazy requests are dropped, so it is not read twice.
  }
  Publish();
}

void ProcessesController::StopFiles() {
  if (!stopped()) {
    files_.StopAsking();
    OnFiles(false);
  }
}

void ProcessesController::SetSignatures(const services::SignatureOptions& options) {
  if (stopped()) {
    return;
  }
  if (signature_options_.verify && !options.verify) {
    files_.ForgetSignatures();
  }
  const bool turned_on = signatures_followed_ && !signature_options_.verify && options.verify;
  signatures_followed_ = true;
  signature_options_ = options;
  if (turned_on && !choice_.columns.Shows(snapshot::ProcessColumn::kSigner)) {
    services::ProcessesViewChoice next = choice_;
    std::vector<snapshot::ProcessColumn> shown;
    for (const snapshot::ShownColumn& column : choice_.columns.columns()) {
      shown.push_back(column.column);
    }
    shown.push_back(snapshot::ProcessColumn::kSigner);
    next.columns = choice_.columns.WithShown(shown);
    Choose(std::move(next));  // Saved, as the user's choice.
  }
  FollowFiles();
  OnFiles(false);
}

void ProcessesController::SetMinimized(bool minimized) {
  if (!stopped() && minimized != minimized_) {
    minimized_ = minimized;
    FollowFiles();
    FollowCounters();
    Publish();
  }
}

}  // namespace qi::controllers
