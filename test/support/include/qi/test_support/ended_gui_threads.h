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

// "ended <id> '<name>' <start module>, ..." ("ended none"; "?" for an unread start module).
[[nodiscard]] std::wstring EndedThreadsText(std::span<const GuiThreadRecord> ended);

// The threads of `gui_after` that `gui_before` does not list and `running_before` lists with the
// same id and name: threads that ran at the first reading and became GUI threads since. Matching
// the name excludes a thread started later on the id of one that ended.
[[nodiscard]] std::vector<GuiThreadRecord> BecameGuiThreads(
    std::span<const GuiThreadRecord> gui_before, std::span<const GuiThreadRecord> running_before,
    std::span<const GuiThreadRecord> gui_after);

// The threads of `gui_after` that `gui_before` does not list by id and `running_before` does not
// list with the same id and name: threads started since the first reading, on a new id or on the
// id of one that ended, that are GUI threads now. A Workers pool starts its threads on demand.
[[nodiscard]] std::vector<GuiThreadRecord> StartedGuiThreads(
    std::span<const GuiThreadRecord> gui_before, std::span<const GuiThreadRecord> running_before,
    std::span<const GuiThreadRecord> gui_after);

// Whether a USER count change of `user_delta` with a GDI change of `gdi_delta` is the GUI threads
// that came and went: `gdi_delta` is 0 and `user_delta` is the size of `became` plus `started`
// minus the size of `ended`. Each thread in `ended` is named other than "qi-..." and has a start
// module read and other than `test_module` (the test executable, where every other thread the test
// creates starts; empty fails when `ended` is not). Each thread in `became` and `started` is a
// Workers pool thread ("qi-cpu-..." or "qi-io-..."): a dedicated or terminable qi- thread is not
// excused. A pool thread becomes a GUI thread at its first user32 call, such as the PostMessageW of
// a dispatcher post. That a GUI thread holds one USER object until it ends is assumed;
// GuiThreadCalibrationTest measures the one USER object per conversion.
[[nodiscard]] bool GuiThreadsAccountFor(std::int64_t gdi_delta, std::int64_t user_delta,
                                        std::span<const GuiThreadRecord> ended,
                                        std::span<const GuiThreadRecord> became,
                                        std::span<const GuiThreadRecord> started,
                                        std::wstring_view test_module);

// "became GUI <id> '<name>', ..." ("became GUI none").
[[nodiscard]] std::wstring BecameGuiThreadsText(std::span<const GuiThreadRecord> became);

// "started GUI <id> '<name>', ..." ("started GUI none").
[[nodiscard]] std::wstring StartedGuiThreadsText(std::span<const GuiThreadRecord> started);

}  // namespace qi::test_support
