#include "qi/paths/file_identity.h"

#include <expected>

#include "qi/native/devices.h"

namespace qi::paths {

Result<FileIdentity> Identify(const std::wstring& path) {
  const Result<native::FileIdentityFields> fields = native::QueryFileIdentity(path);
  if (!fields) {
    return std::unexpected(fields.error());
  }
  return FileIdentity{.volume_serial = fields->volume_serial,
                      .file_id = fields->file_id,
                      .last_write = fields->last_write,
                      .size = fields->size};
}

}  // namespace qi::paths
