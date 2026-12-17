#include "qi/paths/file_identity.h"

#include <string>

#include "qi/native/devices.h"
#include "qi/native/open_file.h"

namespace qi::paths {
namespace {

[[nodiscard]] FileIdentity FromFields(const native::FileIdentityFields& fields) {
  return {.volume_serial = fields.volume_serial,
          .file_id = fields.file_id,
          .last_write = fields.last_write,
          .change_time = fields.change_time,
          .size = fields.size};
}

}  // namespace

Result<FileIdentity> Identify(const std::wstring& path) {
  return native::QueryFileIdentity(path).transform(&FromFields);
}

Result<FileIdentity> Identify(const native::OpenFile& file) {
  return file.Identity().transform(&FromFields);
}

}  // namespace qi::paths
