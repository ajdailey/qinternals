#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/files.h"

namespace qi::native {

// A file open for reading that others can still read, write, replace and delete. Its identity, its
// bytes and its signature (signatures.h) are read through the one handle, so a file replaced
// meanwhile cannot mix two answers; a writer can still change the content between two reads, which
// a second Identity shows. One call at a time: the reads move the handle's file position.
class OpenFile {
 public:
  // Follows links. A folder fails with ERROR_ACCESS_DENIED.
  [[nodiscard]] static Result<OpenFile> Open(const std::wstring& path);

  OpenFile(OpenFile&& other) noexcept;
  OpenFile& operator=(OpenFile&& other) noexcept;
  OpenFile(const OpenFile&) = delete;
  OpenFile& operator=(const OpenFile&) = delete;
  ~OpenFile();

  [[nodiscard]] Result<FileIdentityFields> Identity() const;
  // The bytes of `range`, fewer at the end of the file, none past it.
  [[nodiscard]] Result<std::vector<std::byte>> Read(ByteRange range) const;

  // The path given to Open.
  [[nodiscard]] const std::wstring& path() const noexcept;
  // The HANDLE, owned by this object.
  [[nodiscard]] void* handle() const noexcept;

 private:
  struct State;
  explicit OpenFile(std::unique_ptr<State> state) noexcept;

  std::unique_ptr<State> state_;
};

}  // namespace qi::native
