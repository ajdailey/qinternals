#include "qi/cli/network_command.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "pid_text.h"
#include "qi/cli/network_output.h"
#include "qi/controllers/network_controller.h"
#include "qi/services/network_choices.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_counters_service.h"
#include "qi/services/network_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/network_columns.h"

namespace qi::cli {
namespace {

// The list never shows, so it never watches: the interval is not used.
constexpr std::chrono::seconds kUnusedInterval{1};

}  // namespace

// The console view: the rows once each name has its answer, then the unread tables to stderr, and
// `finished`. The list never shows, so it never counts: the counters service it stands for starts
// no session and no counts arrive. A notice of an unread table repeats what stderr prints, and qi
// network keeps no choice: both go nowhere.
class NetworkCommand::Output final : public controllers::NetworkView,
                                     public controllers::Notices,
                                     public services::NetworkChoices,
                                     public services::NetworkCountersService {
 public:
  Output(NetworkTexts texts, LineWriter out, LineWriter err, const log::NetworkArguments& arguments)
      : texts_(std::move(texts)),
        out_(std::move(out)),
        err_(std::move(err)),
        csv_(arguments.csv),
        numeric_(arguments.numeric) {}

  void ShowRows(const std::shared_ptr<const services::NetworkRows>& rows) override { rows_ = rows; }

  void ShowNames(const std::shared_ptr<const services::AddressNameMap>& names) override {
    names_ = names;
  }

  void ShowCounters(
      const std::shared_ptr<const services::NetworkCounterTable>& /*counters*/) override {}

  void Notify(controllers::NoticeKind /*kind*/, std::wstring /*detail*/,
              bool /*warning*/) override {}

  void SaveResolve(bool /*resolve*/) override {}

  void Count(services::CounterSubscriber /*subscriber*/, std::chrono::milliseconds /*interval*/,
             std::uint64_t /*generation*/,
             services::Updates<services::CounterUpdate> /*updates*/) override {}

  void Stop(services::CounterSubscriber /*subscriber*/) override {}

  void SaveNetworkColumns(const snapshot::NetworkLayout& /*columns*/,
                          const std::optional<services::NetworkOrder>& /*order*/) override {}

  void ShowState(const controllers::NetworkState& state) override {
    if (done_) {
      return;
    }
    if (!state.failure.empty()) {
      done_ = true;
      static_cast<void>(err_(NetworkFailure(state.failure, texts_)));
      Finished();
      return;
    }
    if (!rows_ || state.resolving || state.busy_count > 0) {
      return;
    }
    done_ = true;
    printed_ = true;
    Print();
    for (const snapshot::FamilyFailure& failure : state.failures) {
      static_cast<void>(err_(NetworkTableFailure(failure, texts_)));
    }
    tables_failed_ = !state.failures.empty();
    Finished();
  }

  void SetFinished(std::function<void()> finished) { finished_ = std::move(finished); }
  // Prints nothing from here on: the run is over, or stopped by a console event.
  void Close() noexcept { done_ = true; }
  // The rows printed whole: every table read and every write done.
  [[nodiscard]] bool complete() const noexcept {
    return printed_ && !tables_failed_ && !write_failed_;
  }

 private:
  void Print() {
    const NetworkNaming naming{
        .names = names_.get(), .ports = &rows_->snapshot->port_names, .numeric = numeric_};
    if (csv_) {
      write_failed_ = !out_(texts_.csv_header);
    }
    for (const services::ShownEndpoint& shown : rows_->rows) {
      if (write_failed_) {
        return;
      }
      write_failed_ = !out_(csv_ ? NetworkCsvRow(shown.row, naming, texts_)
                                 : FormatNetworkRow(shown.row, naming, texts_));
    }
  }

  void Finished() {
    if (finished_) {
      finished_();
    }
  }

  NetworkTexts texts_;
  LineWriter out_;
  LineWriter err_;
  bool csv_;
  bool numeric_;
  std::shared_ptr<const services::NetworkRows> rows_;
  std::shared_ptr<const services::AddressNameMap> names_;
  bool done_ = false;
  bool printed_ = false;
  bool tables_failed_ = false;
  bool write_failed_ = false;
  std::function<void()> finished_;
};

NetworkCommand::NetworkCommand(log::NetworkArguments arguments, NetworkTexts texts, LineWriter out,
                               LineWriter err)
    : arguments_(std::move(arguments)),
      output_(
          std::make_unique<Output>(std::move(texts), std::move(out), std::move(err), arguments_)) {}

NetworkCommand::~NetworkCommand() { Finish(); }

void NetworkCommand::Start(services::NetworkService& service, std::function<void()> finished) {
  controller_ = std::make_unique<controllers::NetworkController>(
      service, *output_, *output_, *output_, *output_, kUnusedInterval,
      services::NetworkViewChoice{.resolve = !arguments_.numeric},
      controllers::LookupScope::kAllRows);
  output_->SetFinished(std::move(finished));
  controller_->Start();
  services::NetworkFilter filter;
  if (const std::optional<std::uint32_t> pid = detail::PidOf(arguments_.process)) {
    filter.pid = pid;
  } else {
    filter.process = arguments_.process;
  }
  controller_->SetFilter(std::move(filter));
  controller_->RefreshNow();
}

void NetworkCommand::Finish() {
  if (!controller_) {
    return;
  }
  output_->Close();
  controller_->Stop();
  exit_code_ = output_->complete() ? kHandlesOk : kHandlesFailed;
}

}  // namespace qi::cli
