#pragma once

// The capture's fake service and view, shared by the CaptureController and qi capture tests.

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "fakes.h"
#include "qi/common/expected.h"
#include "qi/controllers/capture_controller.h"
#include "qi/services/busy.h"
#include "qi/services/capture_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {

// Completes nothing by itself: the test posts each result and update.
class FakeCaptureService final : public services::CaptureService {
 public:
  FakeCaptureService(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
      : check_(&check), dispatcher_(&dispatcher) {}

  services::Ticket Start(services::CaptureStart start, std::uint64_t generation,
                         services::BusyGuard busy,
                         services::Updates<services::CaptureUpdate> updates,
                         services::Completion<services::CaptureUpdate> done) override {
    check_->Check("Start");
    starts_.push_back(std::move(start));
    update_generation_ = generation;
    updates_ = std::make_shared<services::Updates<services::CaptureUpdate>>(std::move(updates));
    start_call_.Take(generation, std::move(busy), std::move(done));
    return start_call_.Ticket();
  }
  void Stop(std::uint64_t generation, services::BusyGuard busy,
            services::Completion<services::CaptureUpdate> done) override {
    check_->Check("Stop");
    stop_call_.Take(generation, std::move(busy), std::move(done));
  }
  [[nodiscard]] services::CaptureUpdate Current() const override { return current_; }
  services::CaptureUpdate Clear() override {
    check_->Check("Clear");
    ++clears_;
    return current_;
  }
  services::Ticket Export(std::wstring path, std::uint64_t generation, services::BusyGuard busy,
                          services::Updates<services::ExportProgress> progress,
                          services::Completion<services::ExportedFile> done) override {
    check_->Check("Export");
    exports_.push_back(std::move(path));
    export_generation_ = generation;
    progress_ = std::make_shared<services::Updates<services::ExportProgress>>(std::move(progress));
    export_call_.Take(generation, std::move(busy), std::move(done));
    return export_call_.Ticket();
  }

  services::Ticket Load(services::CaptureLoad load, std::uint64_t generation,
                        services::BusyGuard busy,
                        services::Completion<services::CaptureUpdate> done) override {
    check_->Check("Load");
    loads_.push_back(std::move(load));
    load_call_.Take(generation, std::move(busy), std::move(done));
    return load_call_.Ticket();
  }

  // Posts what the capture's updates and results would, then drains.
  void Update(const services::CaptureUpdate& update) { UpdateFrom(update_generation_, update); }
  // Update with the generation of an earlier start.
  void UpdateFrom(std::uint64_t generation, const services::CaptureUpdate& update) {
    dispatcher_->Post(L"mock update", [updates = updates_, generation, taken = update] {
      (*updates)(generation, taken);
    });
    static_cast<void>(dispatcher_->Drain());
  }
  void Started(Result<services::CaptureUpdate> result) {
    static_cast<void>(start_call_.Complete(*dispatcher_, std::move(result)));
    static_cast<void>(dispatcher_->Drain());
  }
  void Stopped(Result<services::CaptureUpdate> result) {
    static_cast<void>(stop_call_.Complete(*dispatcher_, std::move(result)));
    static_cast<void>(dispatcher_->Drain());
  }
  void Loaded(Result<services::CaptureUpdate> result) {
    static_cast<void>(load_call_.Complete(*dispatcher_, std::move(result)));
    static_cast<void>(dispatcher_->Drain());
  }
  void Progress(const services::ExportProgress& progress) {
    dispatcher_->Post(L"mock progress", [updates = progress_, generation = export_generation_,
                                         taken = progress] { (*updates)(generation, taken); });
    static_cast<void>(dispatcher_->Drain());
  }
  void Exported(Result<services::ExportedFile> result) {
    static_cast<void>(export_call_.Complete(*dispatcher_, std::move(result)));
    static_cast<void>(dispatcher_->Drain());
  }

  [[nodiscard]] std::uint64_t update_generation() const noexcept { return update_generation_; }

  // What Current and Clear return.
  [[nodiscard]] services::CaptureUpdate& current() noexcept { return current_; }
  [[nodiscard]] const std::vector<services::CaptureStart>& starts() const noexcept {
    return starts_;
  }
  [[nodiscard]] const std::vector<std::wstring>& exports() const noexcept { return exports_; }
  [[nodiscard]] const std::vector<services::CaptureLoad>& loads() const noexcept { return loads_; }
  [[nodiscard]] int clears() const noexcept { return clears_; }
  [[nodiscard]] Pending<services::CaptureUpdate>& start_call() noexcept { return start_call_; }
  [[nodiscard]] Pending<services::CaptureUpdate>& stop_call() noexcept { return stop_call_; }
  [[nodiscard]] Pending<services::ExportedFile>& export_call() noexcept { return export_call_; }
  [[nodiscard]] Pending<services::CaptureUpdate>& load_call() noexcept { return load_call_; }

 private:
  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  services::CaptureUpdate current_{};
  std::vector<services::CaptureStart> starts_;
  std::vector<std::wstring> exports_;
  std::vector<services::CaptureLoad> loads_;
  int clears_ = 0;
  Pending<services::CaptureUpdate> start_call_;
  Pending<services::CaptureUpdate> stop_call_;
  Pending<services::ExportedFile> export_call_;
  Pending<services::CaptureUpdate> load_call_;
  std::shared_ptr<services::Updates<services::CaptureUpdate>> updates_;
  std::shared_ptr<services::Updates<services::ExportProgress>> progress_;
  std::uint64_t update_generation_ = 0;
  std::uint64_t export_generation_ = 0;
};

class FakeCaptureView final : public CaptureView {
 public:
  explicit FakeCaptureView(ThreadCheck& check) : check_(&check) {}

  void ShowCaptureState(const CaptureState& state) override {
    check_->Check("ShowCaptureState");
    states_.push_back(state);
  }

  [[nodiscard]] const std::vector<CaptureState>& states() const noexcept { return states_; }

 private:
  ThreadCheck* check_;
  std::vector<CaptureState> states_;
};

}  // namespace qi::controllers
