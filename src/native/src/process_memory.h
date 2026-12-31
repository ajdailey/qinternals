#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "layouts/layout_table.h"
#include "qi/common/expected.h"
#include "qi/native/system_calls.h"

namespace qi::native {

// Copies out.size() bytes at `address` of `process`, opened with PROCESS_VM_READ. Fails unless
// every byte is read. The memory belongs to another process and can change or be freed between
// reads: every value read is untrusted. The read can wait for a page (SystemCalls). `out` stays
// until it returns, also in a call that was given up: it is on the heap or on this thread's stack.
[[nodiscard]] Result<void> ReadProcessBytes(HANDLE process, std::uint64_t address,
                                            std::span<std::byte> out,
                                            const SystemCalls& calls = DirectCalls());

[[nodiscard]] Result<std::uint32_t> ReadProcessUlong(HANDLE process, std::uint64_t address);

// A pointer at `address`: 8 bytes for a 64-bit layout, 4 bytes zero-extended for WOW64.
[[nodiscard]] Result<std::uint64_t> ReadProcessPointer(HANDLE process, std::uint64_t address,
                                                       layouts::ProcessWidth width);

// The UNICODE_STRING at `address` and the text its Buffer points to, at Buffer plus
// `buffer_base` when Buffer is not null. Length is 16 bits, so the text is at most 32,767
// characters.
[[nodiscard]] Result<std::wstring> ReadProcessUnicodeString(HANDLE process, std::uint64_t address,
                                                            layouts::ProcessWidth width,
                                                            std::uint64_t buffer_base = 0);

}  // namespace qi::native
