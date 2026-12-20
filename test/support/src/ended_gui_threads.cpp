#include "qi/test_support/ended_gui_threads.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qi::test_support {
namespace {

// "<label><id> '<name>', ..." ("<label>none").
[[nodiscard]] std::wstring ThreadsText(std::wstring_view label,
                                       std::span<const GuiThreadRecord> threads) {
  std::wstring text(label);
  if (threads.empty()) {
    text.append(L"none");
  }
  std::wstring_view separator;
  for (const GuiThreadRecord& thread : threads) {
    text.append(std::format(L"{}{} '{}'", separator, thread.id, thread.name));
    separator = L", ";
  }
  return text;
}

}  // namespace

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

std::vector<GuiThreadRecord> BecameGuiThreads(std::span<const GuiThreadRecord> gui_before,
                                              std::span<const GuiThreadRecord> running_before,
                                              std::span<const GuiThreadRecord> gui_after) {
  std::vector<GuiThreadRecord> became;
  std::ranges::copy_if(
      gui_after, std::back_inserter(became),
      [gui_before, running_before](const GuiThreadRecord& thread) {
        return !std::ranges::contains(gui_before, thread.id, &GuiThreadRecord::id) &&
               std::ranges::any_of(running_before, [&thread](const GuiThreadRecord& running) {
                 return running.id == thread.id && running.name == thread.name;
               });
      });
  return became;
}

std::vector<GuiThreadRecord> StartedGuiThreads(std::span<const GuiThreadRecord> gui_before,
                                               std::span<const GuiThreadRecord> running_before,
                                               std::span<const GuiThreadRecord> gui_after) {
  std::vector<GuiThreadRecord> started;
  std::ranges::copy_if(
      gui_after, std::back_inserter(started),
      [gui_before, running_before](const GuiThreadRecord& thread) {
        return !std::ranges::contains(gui_before, thread.id, &GuiThreadRecord::id) &&
               std::ranges::none_of(running_before, [&thread](const GuiThreadRecord& running) {
                 return running.id == thread.id && running.name == thread.name;
               });
      });
  return started;
}

bool BecameGuiThreadsAccountFor(std::int64_t gdi_delta, std::int64_t user_delta,
                                std::span<const GuiThreadRecord> became,
                                std::span<const GuiThreadRecord> started) {
  if (gdi_delta != 0 || user_delta <= 0 ||
      std::cmp_not_equal(user_delta, became.size() + started.size())) {
    return false;
  }
  const auto named = [](const GuiThreadRecord& thread) { return thread.name.starts_with(L"qi-"); };
  return std::ranges::all_of(became, named) && std::ranges::all_of(started, named);
}

std::wstring BecameGuiThreadsText(std::span<const GuiThreadRecord> became) {
  return ThreadsText(L"became GUI ", became);
}

std::wstring StartedGuiThreadsText(std::span<const GuiThreadRecord> started) {
  return ThreadsText(L"started GUI ", started);
}

}  // namespace qi::test_support
