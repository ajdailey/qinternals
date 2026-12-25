#pragma once

#include <chrono>
#include <cstdint>
#include <string_view>

#include "qi/capture/record_channel.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/session.h"

namespace qi::capture {

// Kernel-File keywords: file name, file I/O, operation end, create, read, write, delete path,
// rename and set-link path (0x10-0x800). Create-new-file (0x1000) repeats creates.
inline constexpr std::uint64_t kFileKeywords = 0xFF0;
inline constexpr std::uint64_t kFileNameKeyword = 0x10;
// Kernel-Process keywords: process, thread, image.
inline constexpr std::uint64_t kProcessKeywords = 0x70;
inline constexpr std::uint64_t kAllKeywords = ~std::uint64_t{0};
// Classic flags of the kernel session: process (command lines), IMAGE_LOAD (the images loaded
// before the start, and each load after it), registry (key control blocks, whose names and
// operations name keys), VAMAP (view maps), DISK_FILE_IO and FILE_IO_INIT (names for the mapped
// files). Left out: FILE_IO, whose completions add events and no names, and DISK_IO, which
// DISK_FILE_IO is documented as needing: on 26300 the name events arrive without it, and nothing
// here reads a disk event.
inline constexpr std::uint32_t kKernelFlags =
    etw::classic_flag::kProcess | etw::classic_flag::kImageLoad | etw::classic_flag::kRegistry |
    etw::classic_flag::kVaMap | etw::classic_flag::kDiskFileIo | etw::classic_flag::kFileIoInit;

inline constexpr std::chrono::seconds kDefaultStopBound{10};

// The kinds of the two sessions (etw::SessionSpec::kind).
inline constexpr std::wstring_view kManifestSessionKind = L"capture";
inline constexpr std::wstring_view kKernelSessionKind = L"kernel";

// ProcessTrace needs a moment to attach: a session stopped with no delay after the start failed it
// with ERROR_INVALID_PARAMETER in 10 of 10 runs, one stopped 5 ms after in none (Windows 11 26300).
// The bound leaves room for a loaded host.
inline constexpr std::chrono::milliseconds kDefaultAttachBound{250};

// What a capture starts with. The buffers and flush timer are provisional until the event rates
// are measured.
struct CaptureOptions {
  bool stacks = true;  // Stacks on file and registry events.
  // Volume queries and device I/O control, from the filter callback events: a costly option. On a
  // Windows build without them the capture runs without these rows (CaptureSessions::filter_rows).
  bool filter_operations = false;
  std::uint32_t buffer_kib = etw::kDefaultBufferKib;
  std::uint32_t minimum_buffers = etw::kDefaultMinimumBuffers;
  std::uint32_t maximum_buffers = etw::kDefaultMaximumBuffers;
  std::chrono::seconds flush_timer{1};
  ChannelLimits manifest_channel = kManifestChannelLimits;
  ChannelLimits kernel_channel = kKernelChannelLimits;
  // How long a stop waits for both consumers to drain, once both sessions are stopped.
  std::chrono::milliseconds stop_bound{kDefaultStopBound};
  // How long after a consumer's ProcessTrace call a stop still waits for its first event, inside
  // stop_bound, before it stops the sessions.
  std::chrono::milliseconds attach_bound{kDefaultAttachBound};
};

// QInternals-capture-<pid>-<create time>: Kernel-File (kFileKeywords, the file name rundown),
// -Registry (every keyword), both with the stacks of the events that make a row; -Process
// (kProcessKeywords) and -Network (every keyword), at the verbose level.
[[nodiscard]] etw::SessionSpec ManifestSessionSpec(const CaptureOptions& options);
// QInternals-kernel-<pid>-<create time>: the system logger with kKernelFlags.
[[nodiscard]] etw::SessionSpec KernelSessionSpec(const CaptureOptions& options);

}  // namespace qi::capture
