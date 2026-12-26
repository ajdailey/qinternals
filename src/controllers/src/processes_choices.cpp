// ProcessesController's saved choices: the heatmap, the highlights, the columns and their sets, the
// update interval, and Choose, which saves and applies every one.

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

#include "qi/controllers/processes_controller.h"
#include "qi/services/busy.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::controllers {

services::ProcessesViewChoice ProcessesController::Normalized(
    services::ProcessesViewChoice choice) {
  if (choice.order.layout == snapshot::ProcessLayout::kFlat &&
      !choice.columns.Shows(choice.order.column)) {
    choice.order = snapshot::ProcessOrder{};
  }
  return choice;
}

void ProcessesController::ToggleHeatmap() {
  if (Enabled(ProcessCommand::kHeatmap)) {
    services::ProcessesViewChoice next = choice_;
    next.heatmap = !choice_.heatmap;
    Choose(std::move(next));
  }
}

void ProcessesController::SetHighlights(const snapshot::HighlightPalette& highlights) {
  if (Enabled(ProcessCommand::kHighlights)) {
    services::ProcessesViewChoice next = choice_;
    next.highlights = highlights;
    Choose(std::move(next));
  }
}

void ProcessesController::SetColumns(const snapshot::ColumnLayout& columns) {
  if (Enabled(ProcessCommand::kColumns)) {
    services::ProcessesViewChoice next = choice_;
    next.columns = columns;
    Choose(std::move(next));
  }
}

snapshot::ColumnSetRefusal ProcessesController::SaveColumnSet(const std::wstring& name) {
  const std::wstring clean = snapshot::CleanSetName(name);
  if (!Enabled(ProcessCommand::kColumnSets) || clean.empty()) {
    return snapshot::ColumnSetRefusal::kNone;
  }
  const auto refusal = snapshot::SaveRefusal(choice_.column_sets, clean);
  if (refusal == snapshot::ColumnSetRefusal::kNone) {
    services::ProcessesViewChoice next = choice_;
    next.column_sets = snapshot::Saved(std::move(next.column_sets), clean, choice_.columns);
    Choose(std::move(next));
  }
  return refusal;
}

void ProcessesController::LoadColumnSet(const std::wstring& name) {
  const auto found = std::ranges::find(choice_.column_sets, name, &snapshot::NamedColumns::name);
  if (Enabled(ProcessCommand::kColumnSets) && found != choice_.column_sets.end()) {
    SetColumns(found->columns);
  }
}

snapshot::ColumnSetRefusal ProcessesController::RenameColumnSet(const ColumnSetRename& rename) {
  const std::wstring clean = snapshot::CleanSetName(rename.to);
  if (!Enabled(ProcessCommand::kColumnSets) || clean.empty()) {
    return snapshot::ColumnSetRefusal::kNone;
  }
  const auto refusal = snapshot::RenameRefusal(choice_.column_sets, rename.from, clean);
  if (refusal == snapshot::ColumnSetRefusal::kNone) {
    services::ProcessesViewChoice next = choice_;
    next.column_sets = snapshot::Renamed(std::move(next.column_sets), rename.from, clean);
    Choose(std::move(next));
  }
  return refusal;
}

void ProcessesController::DeleteColumnSet(const std::wstring& name) {
  if (Enabled(ProcessCommand::kColumnSets)) {
    services::ProcessesViewChoice next = choice_;
    next.column_sets = snapshot::Deleted(std::move(next.column_sets), name);
    Choose(std::move(next));
  }
}

void ProcessesController::SetInterval(std::chrono::milliseconds interval) {
  if (!Enabled(ProcessCommand::kInterval) || interval == choice_.interval ||
      !std::ranges::contains(services::kUpdateIntervals, interval)) {
    return;
  }
  services::ProcessesViewChoice next = choice_;
  next.interval = interval;
  Choose(std::move(next));
  service_.SetInterval(interval);
}

void ProcessesController::ToggleLowerPane() {
  if (Enabled(ProcessCommand::kLowerPane)) {
    services::ProcessesViewChoice next = choice_;
    next.lower_pane = !choice_.lower_pane;
    Choose(std::move(next));
  }
}

void ProcessesController::ShowLowerPane(services::LowerView view) {
  if (Enabled(ProcessCommand::kLowerPane)) {
    services::ProcessesViewChoice next = choice_;
    next.lower_pane = true;
    next.lower_view = view;
    Choose(std::move(next));
  }
}

void ProcessesController::Choose(services::ProcessesViewChoice next) {
  next = Normalized(std::move(next));
  if (next == choice_) {
    return;
  }
  // Saved before the choice is taken: a save that throws leaves the command to repeat.
  settings_.SaveProcessesView(next);
  const services::ProcessesViewChoice before = std::exchange(choice_, std::move(next));
  sort_chosen_ = sort_chosen_ || choice_.order != before.order;
  FollowDotNet();
  FollowFiles();
  FollowCounters();
  if (choice_.interval != before.interval) {
    traffic_.SetInterval(choice_.interval);
    disk_.SetInterval(choice_.interval);
  }
  if (choice_.order != before.order) {
    NotifySortReads();
  }
  if (Requested(choice_) != Requested(before)) {
    service_.SetColumns(Requested(choice_));
  }
  if (choice_.order != before.order || choice_.show_pseudo_rows != before.show_pseudo_rows ||
      choice_.heatmap != before.heatmap || choice_.highlights != before.highlights) {
    RequestArrangement(services::Busy::kBusy);
  }
  Publish();
}

snapshot::ColumnSet ProcessesController::Requested(const services::ProcessesViewChoice& choice) {
  return choice.columns.Requested()
      .Or(choice.highlights.Requested())
      .With(snapshot::Column::kUser)
      .With(snapshot::Column::kImagePath);
}

}  // namespace qi::controllers
