#include "qi/test_support/ended_gui_threads.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <utility>

namespace qi::test_support {

std::vector<GuiThreadRecord> EndedThreads(std::span<const GuiThreadRecord> before,
                                          std::span<const GuiThreadRecord> after) {
  std::vector<GuiThreadRecord> ended;
  std::ranges::copy_if(before, std::back_inserter(ended), [after](const GuiThreadRecord& thread) {
    return !std::ranges::contains(after, thread.id, &GuiThreadRecord::id);
  });
  return ended;
}

bool EndedThreadsAccountFor(std::int64_t gdi_delta, std::int64_t user_delta,
                            std::span<const GuiThreadRecord> ended, std::wstring_view test_module) {
  if (test_module.empty() || gdi_delta != 0 || user_delta >= 0 ||
      std::cmp_not_equal(-user_delta, ended.size())) {
    return false;
  }
  return std::ranges::none_of(ended, [test_module](const GuiThreadRecord& thread) {
    return thread.name.starts_with(L"qi-") || thread.start_module.empty() ||
           thread.start_module == test_module;
  });
}

std::wstring EndedThreadsText(std::span<const GuiThreadRecord> ended) {
  std::wstring text = L"ended ";
  if (ended.empty()) {
    text.append(L"none");
  }
  std::wstring_view separator;
  for (const GuiThreadRecord& thread : ended) {
    text.append(std::format(L"{}{} '{}' {}", separator, thread.id, thread.name,
                            thread.start_module.empty() ? std::wstring_view(L"?")
                                                        : std::wstring_view(thread.start_module)));
    separator = L", ";
  }
  return text;
}

}  // namespace qi::test_support
