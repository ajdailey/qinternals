#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/files.h"

namespace qi::native {

// A file open for reading that others can still read, write, replace and delete, unless opened with
// Sharing::kRead. Its identity, its
// bytes and its signature (signatures.h) are read through the one handle, so a file replaced
// meanwhile cannot mix two answers; a writer can still change the content between two reads, which
// a second Identity shows. One call at a time: the reads move the handle's file position.
class OpenFile {
 public:
  // What others may do with the file while it is open.
  enum class Sharing : std::uint8_t {
    kAll,   // Read, write, rename and delete.
    kRead,  // Read alone: fails with ERROR_SHARING_VIOLATION while a handle may write or delete it.
  };
  // Follows links. A folder fails with ERROR_ACCESS_DENIED. One that another program's
  // opportunistic lock holds up fails after about 250 ms with ERROR_SHARING_VIOLATION.
  [[nodiscard]] static Result<OpenFile> Open(const std::wstring& path,
                                             Sharing sharing = Sharing::kAll);

  OpenFile(OpenFile&& other) noexcept;
  OpenFile& operator=(OpenFile&& other) noexcept;
  OpenFile(const OpenFile&) = delete;
  OpenFile& operator=(const OpenFile&) = delete;
  ~OpenFile();

  [[nodiscard]] Result<FileIdentityFields> Identity() const;
  // The file's name on its volume as the handle reached it (FileNameInfo): "\\x\\a.exe", no
  // volume. Another name of the file, a hard link, gives another one.
  [[nodiscard]] Result<std::wstring> VolumeName() const;
  // The path the handle reached, links resolved (GetFinalPathNameByHandleW, normalized): the DOS
  // form, or the volume GUID form for a volume without a drive letter.
  [[nodiscard]] Result<std::wstring> FinalPath() const;
  // The same as the NT device path, "\\Device\\x\\a.exe": also for a volume with neither name.
  [[nodiscard]] Result<std::wstring> FinalNtPath() const;
  // Whether the file's volume identifies a file by the place of its directory entry, which another
  // file can take: FAT and exFAT (GetVolumeInformationByHandleW's file system name).
  [[nodiscard]] Result<bool> EntryPlaceIds() const;
  [[nodiscard]] Result<std::uint64_t> Size() const;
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
