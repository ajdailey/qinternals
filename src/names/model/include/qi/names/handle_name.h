#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace qi::names {

// Why a handle has no name; the presentation words each reason from its string table.
enum class NameReason : std::uint8_t {
  kNone,           // Named, or an object without a name.
  kPendingIo,      // The query ran past its deadline: pending synchronous I/O.
  kProtected,      // The holder is a protected process.
  kAccessDenied,   // This token may not open the holder or duplicate the handle.
  kUnavailable,    // The interface is unavailable on this Windows build.
  kProcessExited,  // The holder exited after the snapshot.
  kHandleClosed,   // The holder closed the handle after the snapshot.
  kNotDuplicable,  // The object's type cannot be duplicated (EtwRegistration).
  kFailed,         // Another failure, in `detail`.
};
inline constexpr std::size_t kNameReasonCount = 9;

// A handle's name, or the reason it has none.
struct HandleName {
  // NT form for files, keys and named objects; "image(pid)" for a process, "image(pid): tid" for a
  // thread, "DOMAIN\user:<logon id>" for a token. Empty with a reason, or for an unnamed object.
  std::wstring name;
  NameReason reason = NameReason::kNone;
  std::wstring detail;  // The failure of kFailed; the probe's reason for kUnavailable.

  friend bool operator==(const HandleName&, const HandleName&) = default;
};

}  // namespace qi::names
