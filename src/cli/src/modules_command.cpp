#include "qi/cli/modules_command.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pid_text.h"
#include "qi/cli/modules_output.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/modules_controller.h"
#include "qi/native/values.h"
#include "qi/services/module_service.h"

namespace qi::cli {

// The console view: the rows when the search completes, the failures to stderr, and `finished`
// when the search ends.
class ModulesCommand::Output final : public controllers::ModulesView {
 public:
  Output(ModuleTexts texts, LineWriter out, LineWriter err, const log::ModulesArguments& arguments)
      : texts_(std::move(texts)),
        out_(std::move(out)),
        err_(std::move(err)),
        csv_(arguments.csv),
        facts_(arguments.signatures) {}

  void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows,
                const std::vector<std::uint32_t>& /*order*/) override {
    for (const services::FoundModule& row : *rows) {
      if (write_failed_) {
        return;
      }
      write_failed_ = !out_(RowText(row));
    }
  }

  void ShowOrder(const std::vector<std::uint32_t>& /*order*/) override {}

  void ShowState(const controllers::ModulesState& state) override {
    nt_paths_ = state.nt_paths;
    const bool ended = state.search == controllers::SearchState::kDone ||
                       state.search == controllers::SearchState::kFailed ||
                       state.search == controllers::SearchState::kCanceled;
    if (!ended || !searched_ || reported_) {
      searched_ = searched_ || state.search == controllers::SearchState::kSearching;
      return;
    }
    reported_ = true;
    outcome_ = state.search;
    if (state.search == controllers::SearchState::kFailed) {
      static_cast<void>(err_(ModuleSearchFailure(state.failure, texts_)));
    }
    for (const services::ModuleFailure& failure : state.failures) {
      static_cast<void>(err_(ModuleProcessFailure(failure, texts_)));
    }
    if (std::wstring note = SystemViewsLine(state.system_views, texts_);
        state.search == controllers::SearchState::kDone && !note.empty()) {
      static_cast<void>(err_(std::move(note)));
    }
    if (finished_) {
      finished_();
    }
  }

  void WriteHeader() {
    write_failed_ =
        !out_(facts_ ? texts_.csv_header + L"," + texts_.facts_csv_header : texts_.csv_header);
  }
  void WriteError(std::wstring line) { static_cast<void>(err_(std::move(line))); }
  void SetFinished(std::function<void()> finished) { finished_ = std::move(finished); }
  [[nodiscard]] const ModuleTexts& texts() const noexcept { return texts_; }
  [[nodiscard]] std::optional<controllers::SearchState> outcome() const noexcept {
    return outcome_;
  }
  [[nodiscard]] bool write_failed() const noexcept { return write_failed_; }

 private:
  [[nodiscard]] std::wstring RowText(const services::FoundModule& row) const {
    if (csv_) {
      const std::wstring line = ModuleCsvRow(row, nt_paths_, texts_);
      return facts_ ? WithModuleFactsCsv(line, row, texts_) : line;
    }
    const std::wstring line = FormatModuleRow(row, nt_paths_, texts_);
    return facts_ ? WithModuleFacts(line, row, texts_) : line;
  }

  ModuleTexts texts_;
  LineWriter out_;
  LineWriter err_;
  bool csv_;
  bool facts_;
  bool nt_paths_ = false;
  bool searched_ = false;
  bool reported_ = false;
  bool write_failed_ = false;
  std::optional<controllers::SearchState> outcome_;
  std::function<void()> finished_;
};

namespace {

// What the arguments ask of the files: nothing without -s or -u.
[[nodiscard]] std::optional<services::ModuleCheck> CheckOf(const log::ModulesArguments& arguments) {
  if (!arguments.signatures) {
    return std::nullopt;
  }
  return services::ModuleCheck{.revocation = arguments.cache_only
                                                 ? native::RevocationMode::kCacheOnly
                                                 : native::RevocationMode::kOnline,
                               .unverified_only = arguments.unverified};
}

}  // namespace

ModulesCommand::ModulesCommand(log::ModulesArguments arguments, ModuleTexts texts, LineWriter out,
                               LineWriter err)
    : arguments_(std::move(arguments)),
      output_(
          std::make_unique<Output>(std::move(texts), std::move(out), std::move(err), arguments_)) {}

ModulesCommand::~ModulesCommand() { Finish(); }

void ModulesCommand::Start(services::ModuleService& service, std::function<void()> finished) {
  controller_ = std::make_unique<controllers::ModulesController>(
      service, *output_,
      services::ModuleQuery{.pattern = {},
                            .pid = std::nullopt,
                            .process = {},
                            .share_headers = true,
                            .check = CheckOf(arguments_)});
  controller_->Start();
  controller_->SetRegex(arguments_.regex);
  controller_->SetPattern(arguments_.pattern);
  controller_->SetNtPaths(arguments_.nt_paths);
  if (const std::optional<std::uint32_t> pid = detail::PidOf(arguments_.process)) {
    controller_->SetProcess(pid, {});
  } else {
    controller_->SetProcess(std::nullopt, arguments_.process);
  }
  if (const std::optional<query::RegexError>& refused = controller_->state().pattern_error) {
    output_->WriteError(
        PatternRefusal(*refused, output_->texts().invalid_pattern, output_->texts().problems));
    exit_code_ = kHandlesUsage;
    finished();
    return;
  }
  if (arguments_.csv) {
    output_->WriteHeader();
    if (output_->write_failed()) {
      finished();
      return;
    }
  }
  output_->SetFinished(std::move(finished));
  controller_->Search();
}

void ModulesCommand::Finish() {
  if (!controller_) {
    return;
  }
  controller_->Stop();
  if (exit_code_ == kHandlesUsage) {
    return;
  }
  exit_code_ = output_->outcome() == controllers::SearchState::kDone && !output_->write_failed()
                   ? kHandlesOk
                   : kHandlesFailed;
}

}  // namespace qi::cli
