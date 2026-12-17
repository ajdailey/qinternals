#include "qi/enrich/file_source.h"

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "image_headers.h"
#include "qi/enrich/version_facts.h"
#include "qi/native/open_file.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich {
namespace {

class SystemFile final : public SourceFile {
 public:
  explicit SystemFile(native::OpenFile file) : file_(std::move(file)) {}

  [[nodiscard]] Result<paths::FileIdentity> Identity() override { return paths::Identify(file_); }

  [[nodiscard]] Result<native::SignatureFacts> Signature(native::RevocationMode mode) override {
    const Result<std::optional<pe::ImageHeaders>> headers =
        Identity().and_then([this](const paths::FileIdentity& identity) {
          return detail::ReadImageHeaders(identity.size, Reader());
        });
    if (!headers) {
      return std::unexpected(headers.error());
    }
    const bool present = headers->has_value() && (*headers)->certificate_table.offset != 0 &&
                         (*headers)->certificate_table.size != 0;
    return native::ReadSignature(
        file_, mode, present ? native::SignatureData::kPresent : native::SignatureData::kNone);
  }

  [[nodiscard]] Result<VersionFacts> Version() override {
    const Result<paths::FileIdentity> identity = Identity();
    if (!identity) {
      return std::unexpected(identity.error());
    }
    return ReadVersionFacts(identity->size, Reader());
  }

 private:
  [[nodiscard]] pe::ReadRange Reader() const {
    return [this](pe::FileRange range) {
      return file_.Read({.offset = range.offset, .count = range.size});
    };
  }

  native::OpenFile file_;
};

}  // namespace

Result<std::unique_ptr<SourceFile>> SystemFiles::Open(const std::wstring& path) {
  return native::OpenFile::Open(path).transform(
      [](native::OpenFile&& file) -> std::unique_ptr<SourceFile> {
        return std::make_unique<SystemFile>(std::move(file));
      });
}

}  // namespace qi::enrich
