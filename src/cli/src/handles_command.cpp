#include "qi/cli/handles_command.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/cli/handles_output.h"
#include "qi/controllers/handles_controller.h"
#include "qi/services/handle_service.h"

namespace qi::cli {
namespace {

// A PID when `text` is all decimal digits and fits.
[[nodiscard]] std::optional<std::uint32_t> PidOf(const std::wstring& text) {
  constexpr std::size_t kMaxDigits = 9;
  constexpr std::uint32_t kDecimal = 10;
  if (text.empty() || text.size() > kMaxDigits ||
      !std::ranges::all_of(text, [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
    return std::nullopt;
  }
  std::uint32_t pid = 0;
  for (const wchar_t c : text) {
    pid = (pid * kDecimal) + static_cast<std::uint32_t>(c - L'0');
  }
  return pid;
}

}  // namespace

// The console view: each row as a line, the failure to stderr, and `finished` when the search
// ends.
class HandlesCommand::Output final : public controllers::HandlesView {
 public:
  Output(HandleTexts texts, LineWriter out, LineWriter err, bool csv)
      : texts_(std::move(texts)), out_(std::move(out)), err_(std::move(err)), csv_(csv) {}

  // Prints the rows not printed yet: a search appends to the same vector.
  void ShowRows(const std::shared_ptr<const std::vector<services::FoundHandle>>& rows) override {
    if (rows != shown_) {
      shown_ = rows;
      printed_ = 0;
    }
    for (; shown_ && printed_ < shown_->size(); ++printed_) {
      const services::FoundHandle& row = shown_->at(printed_);
      if (!write_failed_ &&
          !out_(csv_ ? CsvRow(row, nt_paths_, texts_) : FormatRow(row, nt_paths_, texts_))) {
        WriteFailed();
      }
    }
  }

  // qi handles prints in the order found and never sorts.
  void ShowOrder(const std::vector<std::uint32_t>& /*order*/) override {}

  void ShowState(const controllers::HandlesState& state) override {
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
      static_cast<void>(err_(SearchFailure(state.failure, texts_)));
    }
    if (finished_) {
      finished_();
    }
  }

  void WriteHeader() {
    if (!out_(texts_.csv_header)) {
      WriteFailed();
    }
  }
  // Runs `stop` on the first failed write: nothing more can be shown.
  void SetWriteFailed(std::function<void()> stop) { stop_ = std::move(stop); }
  void WriteError(std::wstring line) { static_cast<void>(err_(std::move(line))); }
  void SetFinished(std::function<void()> finished) { finished_ = std::move(finished); }
  [[nodiscard]] const HandleTexts& texts() const noexcept { return texts_; }
  [[nodiscard]] std::optional<controllers::SearchState> outcome() const noexcept {
    return outcome_;
  }
  [[nodiscard]] bool write_failed() const noexcept { return write_failed_; }

 private:
  void WriteFailed() {
    write_failed_ = true;
    if (stop_) {
      stop_();
    }
  }

  HandleTexts texts_;
  LineWriter out_;
  LineWriter err_;
  bool csv_;
  bool nt_paths_ = false;
  std::shared_ptr<const std::vector<services::FoundHandle>> shown_;
  std::size_t printed_ = 0;
  bool searched_ = false;
  bool reported_ = false;
  bool write_failed_ = false;
  std::optional<controllers::SearchState> outcome_;
  std::function<void()> finished_;
  std::function<void()> stop_;
};

HandlesCommand::HandlesCommand(log::HandlesArguments arguments, HandleTexts texts, LineWriter out,
                               LineWriter err)
    : arguments_(std::move(arguments)),
      output_(std::make_unique<Output>(std::move(texts), std::move(out), std::move(err),
                                       arguments_.csv)) {}

HandlesCommand::~HandlesCommand() { Finish(); }

void HandlesCommand::Start(services::HandleService& service, std::function<void()> finished) {
  controller_ = std::make_unique<controllers::HandlesController>(service, *output_);
  output_->SetWriteFailed([this] { controller_->Cancel(); });
  controller_->Start();
  controller_->SetRegex(arguments_.regex);
  controller_->SetPattern(arguments_.pattern);
  controller_->SetType(arguments_.type);
  controller_->SetUnnamed(arguments_.unnamed);
  controller_->SetNtPaths(arguments_.nt_paths);
  if (const std::optional<std::uint32_t> pid = PidOf(arguments_.process)) {
    controller_->SetProcess(pid, {});
  } else {
    controller_->SetProcess(std::nullopt, arguments_.process);
  }
  if (const std::optional<query::RegexError>& refused = controller_->state().pattern_error) {
    output_->WriteError(PatternRefusal(*refused, output_->texts()));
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

void HandlesCommand::Finish() {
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
