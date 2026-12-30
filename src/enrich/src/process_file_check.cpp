#include "process_file_check.h"

#include <wil/resource.h>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "image_compare.h"
#include "qi/common/error.h"
#include "qi/enrich/file_facts.h"
#include "qi/workers/process_reads.h"

namespace qi::enrich::detail {
namespace {

constexpr std::uint32_t kErrorCancelled = 1223;       // ERROR_CANCELLED
constexpr std::uint32_t kErrorFileInvalid = 1006;     // ERROR_FILE_INVALID: altered meanwhile.
constexpr std::uint32_t kErrorSharingViolation = 32;  // ERROR_SHARING_VIOLATION

}  // namespace

Result<void> WhileLockedRetried(FileSource& files, const std::wstring& path,
                                const FileSource::Held& held) {
  Result<void> locked = files.WhileLocked(path, held);
  if (!locked && locked.error().code() == kErrorSharingViolation) {
    locked = files.WhileLocked(path, held);
  }
  return locked;
}

Result<ProcessFileCheck::OpenedFile> ProcessFileCheck::Open(const std::wstring& path) const {
  Result<std::unique_ptr<SourceFile>> file = files_->Open(path);
  if (!file) {
    return std::unexpected(file.error());
  }
  const Result<paths::FileIdentity> identity = (*file)->Identity();
  if (!identity) {
    return std::unexpected(identity.error());
  }
  return OpenedFile{.file = *std::move(file), .identity = *identity};
}

Result<std::wstring> ProcessFileCheck::Locate(const FileTarget& target) const {
  return target.base ? files_->MappedPath(*target.process, *target.base)
                     : files_->ImagePath(*target.process);
}

std::optional<Error> ProcessFileCheck::NotItsFile(const FileTarget& target,
                                                  const std::wstring& path,
                                                  const OpenedFile& opened) const {
  std::optional<Error> wrong;
  const Result<void> locked =
      WhileLockedRetried(*files_, path, [&](const FileSource::LockedFile& file) {
        const Result<std::wstring> opened_name = opened.file->Name();
        const Result<std::wstring> now = Locate(target);
        if (!opened_name || !now) {
          wrong = opened_name ? now.error() : opened_name.error();
        } else if (file.identity != opened.identity || file.name != *opened_name || *now != path) {
          wrong = Error::Win32(kErrorFileInvalid, L"the file was renamed while it was read");
        }
      });
  return locked ? wrong : std::optional<Error>(locked.error());
}

ProcessFileCheck::ImageFinding ProcessFileCheck::CompareImages(const OpenedFile& opened,
                                                               const ProcessKey& process,
                                                               const std::wstring& path,
                                                               const std::stop_token& stop) const {
  const auto end = wil::scope_exit([&opened]() noexcept { opened.file->EndImages(); });
  if (const Result<bool> secure = files_->SecureProcess(process); secure && *secure) {
    return {.differs = std::nullopt, .reason = kSecureProcess};
  }
  const Result<std::vector<ImageMemory>> images = files_->ProcessImage(
      process, opened.identity, path.substr(path.find_last_of(L'\\') + 1), stop);
  if (!images) {
    return {.differs = std::nullopt, .reason = images.error().ToString()};
  }
  ImageFinding finding;
  bool compared = false;
  for (const ImageMemory& image : *images) {
    if (stop.stop_requested()) {
      return {.differs = std::nullopt,
              .reason = Error::Win32(kErrorCancelled, L"image comparison canceled").ToString()};
    }
    if (image.left_out) {
      finding.left_out = image.not_read ? image.not_read->ToString() : std::wstring();
      compared = true;  // Mappings of the file.
      continue;
    }
    const Result<std::optional<std::wstring>> difference =
        image.not_read ? std::unexpected(*image.not_read) : opened.file->CompareImage(image, stop);
    if (!difference && finding.reason.empty()) {
      finding.reason = difference.error().ToString();
    } else if (difference && *difference) {
      return {.differs = *difference, .reason = {}};
    }
    const bool unmapped = !difference && difference.error().code() == kErrorMappingUnmapped;
    // A read given up says nothing about the image, wherever its base came from.
    const bool given_up = !difference && workers::WasGivenUp(difference.error());
    compared = compared || difference.has_value() || given_up || (image.mapped && !unmapped);
  }
  if (!compared) {
    // The mappings vanish when the process exits: asked after the walk, an ending process is not
    // read; a live one runs no image of its file.
    if (std::ranges::any_of(*images, [](const ImageMemory& image) { return image.exited(); })) {
      return {.differs = std::nullopt, .reason = ExitedError(L"image").ToString()};
    }
    return {.differs = L"no mapping of the file", .reason = {}};
  }
  return finding;
}

FileFactsDone ProcessFileCheck::WithFinding(FileFactsDone done, ImageFinding finding) {
  return [inner = std::move(done),
          finding = std::move(finding)](const FileFactsResult& result) mutable {
    if (!result || !(*result)->signature) {
      inner(result);
      return;
    }
    FileFacts facts = **result;
    if (finding.differs) {
      facts.signature = Signature{.verdict = Verdict::kImageDiffers,
                                  .mode = facts.signature->mode,
                                  .image = *finding.differs};
    } else {
      const bool partly = finding.left_out && TrustsFile(*facts.signature);
      facts.signature->image = finding.reason.empty() && !partly
                                   ? finding.left_out.value_or(std::wstring())
                                   : finding.reason;
      if (partly) {
        facts.signature->revocation_known = facts.signature->verdict == Verdict::kVerified;
        facts.signature->verdict = Verdict::kPartlyCompared;
      }
    }
    inner(std::make_shared<const FileFacts>(std::move(facts)));
  };
}

}  // namespace qi::enrich::detail
