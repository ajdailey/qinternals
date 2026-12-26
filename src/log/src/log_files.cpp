#include "qi/log/log_files.h"

#include <expected>
#include <utility>

#include "qi/native/files.h"

namespace qi::log {
namespace {

class NativeLogFile final : public LogFile {
 public:
  explicit NativeLogFile(native::AppendFile file) noexcept : file_(std::move(file)) {}

  [[nodiscard]] Result<void> Write(std::span<const std::byte> bytes) override {
    return file_.Write(bytes);
  }
  [[nodiscard]] Result<std::uint64_t> Size() const override { return file_.Size(); }

 private:
  native::AppendFile file_;
};

}  // namespace

Result<std::unique_ptr<LogFile>> NativeLogFiles::Open(const native::HeldDirectory& folder,
                                                      std::wstring_view name) {
  Result<native::AppendFile> file = native::AppendFile::Open(folder, name);
  if (!file) {
    return std::unexpected(file.error());
  }
  return std::make_unique<NativeLogFile>(*std::move(file));
}

Result<void> NativeLogFiles::Move(const native::HeldDirectory& folder, std::wstring_view from,
                                  std::wstring_view to) {
  return native::RenameReplacing(folder, from, to);
}

}  // namespace qi::log
