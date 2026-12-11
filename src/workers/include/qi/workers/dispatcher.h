#pragma once

#include <functional>

namespace qi::workers {

using DispatchTask = std::move_only_function<void()>;

// The one route from a worker to the thread that owns the controllers: the UI thread in
// qinternals.exe, the main thread in qi.exe. Post is called from any thread and never waits for
// that thread; tasks run there in the order posted. After Close every queued and later task is
// dropped.
class Dispatcher {
 public:
  Dispatcher(const Dispatcher&) = delete;
  Dispatcher& operator=(const Dispatcher&) = delete;
  Dispatcher(Dispatcher&&) = delete;
  Dispatcher& operator=(Dispatcher&&) = delete;
  virtual ~Dispatcher() = default;

  virtual void Post(DispatchTask task) = 0;
  virtual void Close() = 0;

 protected:
  Dispatcher() = default;
};

}  // namespace qi::workers
