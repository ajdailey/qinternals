#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace qi::test_support {

// A GUI thread of the test process, read while it runs.
struct GuiThreadRecord {
  std::uint32_t id = 0;
  std::wstring name;          // Its description; empty when it has none.
  std::wstring start_module;  // native::ThreadStartModule; empty when unread.
};

// The threads of `before` whose id `after` does not list.
[[nodiscard]] std::vector<GuiThreadRecord> EndedThreads(std::span<const GuiThreadRecord> before,
                                                        std::span<const GuiThreadRecord> after);

// Whether a USER count change of `user_delta` with a GDI change of `gdi_delta` is the release of
// the USER objects of the GUI threads in `ended`: `user_delta` is -N with N > 0, `ended` holds N
// threads, none named "qi-..." and each with a start module read and other than `test_module`
// (the test executable, where every other thread the test creates starts; empty fails); and
// `gdi_delta` is 0. That a GUI thread holds one USER object until it ends is assumed.
[[nodiscard]] bool EndedThreadsAccountFor(std::int64_t gdi_delta, std::int64_t user_delta,
                                          std::span<const GuiThreadRecord> ended,
                                          std::wstring_view test_module);

// "ended <id> '<name>' <start module>, ..." ("ended none"; "?" for an unread start module).
[[nodiscard]] std::wstring EndedThreadsText(std::span<const GuiThreadRecord> ended);

}  // namespace qi::test_support
