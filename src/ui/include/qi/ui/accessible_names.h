#pragma once

#include <windows.h>

// clang-format off
#include <combaseapi.h>  // First: wil/resource.h declares the MTA cookie after it.
#include <wil/resource.h>
// clang-format on

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace qi::ui {

// The name a screen reader speaks for a control without a label, and a text per row of a list
// view, through Windows' dynamic annotation (IAccPropServices): the controls keep their own
// accessibility providers. Enters the single-threaded apartment on the calling UI thread for its
// lifetime. Without the annotation service every call does nothing. UI thread only; destroy it, or
// call Clear, while the windows it annotated exist.
class AccessibleNames {
 public:
  AccessibleNames();
  AccessibleNames(const AccessibleNames&) = delete;
  AccessibleNames& operator=(const AccessibleNames&) = delete;
  AccessibleNames(AccessibleNames&&) = delete;
  AccessibleNames& operator=(AccessibleNames&&) = delete;
  ~AccessibleNames();

  void Name(HWND window, const std::wstring& name);
  // Makes `window` a polite live region (UI Automation LiveSetting): after its text changes, the
  // caller raises EVENT_OBJECT_LIVEREGIONCHANGED and a screen reader reads the new text.
  void Live(HWND window);
  // Asks `describe` for a row's text (its index from 0, which can be past the last row; empty for
  // none) when a client reads the row's UI Automation FullDescription. Nothing is computed for a
  // row no client reads.
  void DescribeRows(HWND list, std::function<std::wstring(int row)> describe);
  // Removes every annotation; `describe` is not called again.
  void Clear() noexcept;

 private:
  struct Services;
  std::unique_ptr<Services> services_;  // Null without the annotation service.
  std::vector<HWND> named_;
  std::vector<HWND> live_;
  HWND list_ = nullptr;
};

// Loads what AccessibleNames uses, off the UI thread: oleacc.dll, which serves the annotations and
// is also the proxy of IAccPropServer, and the file its start opens. COM keeps the library while
// the result lives: a process with no apartment left frees it. Empty when COM does not start.
// Blocks for the files and the registry: call it from a worker.
[[nodiscard]] wil::unique_mta_usage_cookie LoadAnnotationService();

}  // namespace qi::ui
