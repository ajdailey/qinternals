#include "qi/ui/processes_dialogs.h"

#include <windows.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "qi/controllers/network_controller.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/network_columns.h"
#include "qi/ui/column_dialogs.h"
#include "qi/ui/highlight_dialog.h"
#include "qi/ui/network_cells.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

// Logical pixels.
constexpr SIZE kColumnsSize{.cx = 320, .cy = 420};
constexpr SIZE kSaveSize{.cx = 360, .cy = 130};
constexpr SIZE kSetsSize{.cx = 360, .cy = 320};
constexpr SIZE kHighlightsSize{.cx = 400, .cy = 306};

}  // namespace

ProcessesDialogs::~ProcessesDialogs() = default;

Dialog* ProcessesDialogs::open() const noexcept {
  return dialog_ && dialog_->hwnd() != nullptr ? dialog_.get() : nullptr;
}

std::function<void()> ProcessesDialogs::Release() {
  return [this, alive = std::weak_ptr<int>(alive_)] {
    if (alive.expired()) {
      return;
    }
    context_.dispatcher->Defer(L"release dialog", [this, alive] {
      if (!alive.expired() && open() == nullptr) {
        sets_ = nullptr;
        dialog_.reset();
      }
    });
  };
}

void ProcessesDialogs::Open(std::unique_ptr<Dialog> dialog, int title, SIZE size, bool resizable) {
  sets_ = nullptr;
  dialog_ = std::move(dialog);
  if (!dialog_->Open(context_.modals->Owner(window_), Text(title), size, true, resizable)) {
    dialog_.reset();
  }
}

void ProcessesDialogs::OpenColumns() {
  if (controller_ == nullptr || open() != nullptr) {
    return;
  }
  // Shared: the callback moves without a copy that could throw.
  const auto layout = std::make_shared<const snapshot::ColumnLayout>(controller_->state().columns);
  Open(std::make_unique<ColumnsDialog>(
           context_, ChoicesOf(*layout, kProcessColumns),
           static_cast<std::size_t>(snapshot::ColumnLayout::kFixed),
           ColumnsDialog::Callbacks{.apply =
                                        [this, layout](const std::vector<std::size_t>& chosen) {
                                          controller_->SetColumns(
                                              ChosenLayout(*layout, kProcessColumns, chosen));
                                        },
                                    .closed = Release()}),
       IDS_COLUMNS_TITLE, kColumnsSize, true);
}

void ProcessesDialogs::OpenNetworkColumns(controllers::NetworkController& network) {
  if (open() != nullptr) {
    return;
  }
  const auto layout = std::make_shared<const snapshot::NetworkLayout>(network.state().columns);
  Open(std::make_unique<ColumnsDialog>(
           context_, ChoicesOf(*layout, kNetworkColumns),
           static_cast<std::size_t>(snapshot::NetworkLayout::kFixed),
           ColumnsDialog::Callbacks{.apply =
                                        [&network, layout](const std::vector<std::size_t>& chosen) {
                                          network.SetColumns(
                                              ChosenLayout(*layout, kNetworkColumns, chosen));
                                        },
                                    .closed = Release()}),
       IDS_COLUMNS_TITLE, kColumnsSize, true);
}

void ProcessesDialogs::OpenSaveColumnSet() {
  if (controller_ == nullptr || open() != nullptr) {
    return;
  }
  Open(std::make_unique<SaveColumnSetDialog>(
           context_, SaveColumnSetDialog::Callbacks{.apply =
                                                        [this](const std::wstring& name) {
                                                          return controller_->SaveColumnSet(name);
                                                        },
                                                    .closed = Release()}),
       IDS_SAVE_SET_TITLE, kSaveSize, false);
}

void ProcessesDialogs::OpenColumnSets() {
  if (controller_ == nullptr || open() != nullptr) {
    return;
  }
  auto dialog = std::make_unique<ColumnSetsDialog>(
      context_, controller_->state().column_sets,
      ColumnSetsDialog::Callbacks{
          .rename =
              [this](const controllers::ColumnSetRename& rename) {
                return controller_->RenameColumnSet(rename);
              },
          .remove = [this](const std::wstring& name) { controller_->DeleteColumnSet(name); },
          .closed = Release()});
  ColumnSetsDialog* sets = dialog.get();
  Open(std::move(dialog), IDS_ORGANIZE_TITLE, kSetsSize, true);
  sets_ = open() != nullptr ? sets : nullptr;
}

void ProcessesDialogs::OpenHighlights() {
  if (controller_ == nullptr || open() != nullptr) {
    return;
  }
  Open(std::make_unique<HighlightColorsDialog>(
           context_, controller_->state().highlights, *chooser_,
           HighlightColorsDialog::Callbacks{.apply =
                                                [this](const snapshot::HighlightPalette& palette) {
                                                  controller_->SetHighlights(palette);
                                                },
                                            .closed = Release()}),
       context_.theme->dark() ? IDS_HIGHLIGHT_TITLE_DARK : IDS_HIGHLIGHT_TITLE_LIGHT,
       kHighlightsSize, false);
}

void ProcessesDialogs::ShowState(const controllers::ProcessesState& state) {
  if (sets_ != nullptr && open() != nullptr) {
    sets_->Show(state.column_sets);
  }
}

void ProcessesDialogs::ApplyTheme() {
  if (Dialog* dialog = open()) {
    dialog->ApplyTheme();
  }
}

void ProcessesDialogs::Close() {
  controller_ = nullptr;
  sets_ = nullptr;
  dialog_.reset();
}

}  // namespace qi::ui
