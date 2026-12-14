#pragma once

#include <functional>
#include <string_view>

namespace qi::workers {

using DispatchTask = std::move_only_function<void()>;

// A dispatched task's name, held until the task runs. consteval: only a constant converts (a
// string literal at every call site), so a queued name cannot dangle; a std::wstring does not
// compile.
class TaskName {
 public:
  // Implicit, so a call site passes the literal itself.
  consteval TaskName(const wchar_t* name) : name_(name) {}

  [[nodiscard]] constexpr std::wstring_view view() const noexcept { return name_; }

 private:
  std::wstring_view name_;
};

// The one route from a worker to the thread that owns the controllers: the UI thread in
// qinternals.exe, the main thread in qi.exe. Post is called from any thread and never waits for
// that thread; tasks run there in the order posted, and `name` names the task where that thread
// times it. After Close every queued and later task is dropped.
class Dispatcher {
 public:
  Dispatcher(const Dispatcher&) = delete;
  Dispatcher& operator=(const Dispatcher&) = delete;
  Dispatcher(Dispatcher&&) = delete;
  Dispatcher& operator=(Dispatcher&&) = delete;
  virtual ~Dispatcher() = default;

  virtual void Post(TaskName name, DispatchTask task) = 0;
  virtual void Close() = 0;

 protected:
  Dispatcher() = default;
};

}  // namespace qi::workers
