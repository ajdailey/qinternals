#include "qi/enrich/file_source.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "image_compare.h"
#include "image_headers.h"
#include "image_regions.h"
#include "image_relocations.h"
#include "qi/common/error.h"
#include "qi/common/process_key.h"
#include "qi/enrich/version_facts.h"
#include "qi/native/modules.h"
#include "qi/native/open_file.h"
#include "qi/native/process_image.h"
#include "qi/native/processes.h"
#include "qi/native/system_calls.h"
#include "qi/native/text.h"
#include "qi/paths/share.h"
#include "qi/pe/pe_image.h"
#include "qi/workers/process_reads.h"

namespace qi::enrich {
namespace {

class SystemFile final : public SourceFile {
 public:
  explicit SystemFile(native::OpenFile file) : file_(std::move(file)) {}

  [[nodiscard]] Result<paths::FileIdentity> Identity() override { return paths::Identify(file_); }

  [[nodiscard]] Result<native::SignatureFacts> Signature(native::RevocationMode mode) override {
    const Result<std::optional<pe::ImageHeaders>> headers = Headers();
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

  [[nodiscard]] Result<std::wstring> Name() override { return file_.VolumeName(); }
  [[nodiscard]] Result<bool> EntryPlaceIds() override { return file_.EntryPlaceIds(); }

  [[nodiscard]] Result<std::optional<std::wstring>> CompareImage(
      const ImageMemory& memory, const std::stop_token& stop) override {
    const Result<paths::FileIdentity> identity = Identity();
    if (!identity) {
      return std::unexpected(identity.error());
    }
    const Result<std::optional<pe::ImageHeaders>> headers = Headers();
    if (!headers) {
      return std::unexpected(headers.error());
    }
    if (!*headers) {
      return std::unexpected(
          Error::Win32(pe::kErrorBadExeFormat, L"the file has no program headers"));
    }
    return detail::DescribeDifference(
        detail::CompareImage(**headers, identity->size, Reader(), relocations_, memory.read,
                             memory.base, stop),
        memory);
  }

  void EndImages() noexcept override { relocations_ = {}; }

  [[nodiscard]] Result<std::optional<PackedSign>> Packed() override {
    return Headers().transform([](const std::optional<pe::ImageHeaders>& headers) {
      return headers ? detail::PackedSignOf(*headers) : std::nullopt;
    });
  }

 private:
  [[nodiscard]] Result<std::optional<pe::ImageHeaders>> Headers() {
    return Identity().and_then([this](const paths::FileIdentity& identity) {
      return detail::ReadImageHeaders(identity.size, Reader());
    });
  }
  [[nodiscard]] pe::ReadRange Reader() const {
    return [this](pe::FileRange range) {
      return file_.Read({.offset = range.offset, .count = range.size});
    };
  }

  native::OpenFile file_;
  detail::FileRelocations relocations_;
};

}  // namespace

Result<std::unique_ptr<SourceFile>> SystemFiles::Open(const std::wstring& path) {
  return native::OpenFile::Open(path).transform(
      [](native::OpenFile&& file) -> std::unique_ptr<SourceFile> {
        return std::make_unique<SystemFile>(std::move(file));
      });
}

namespace {

// `process` opened for a query, refused once its PID names another process.
[[nodiscard]] Result<native::ProcessHandle> OpenProcess(
    const ProcessKey& process,
    native::ProcessAccess access = native::ProcessAccess::kQueryLimited) {
  Result<native::ProcessHandle> handle = native::ProcessHandle::Open(process.pid, access);
  if (!handle) {
    return handle;
  }
  const Result<native::ProcessTimes> times = handle->Times();
  if (!times) {
    return std::unexpected(times.error());
  }
  if (times->create != process.create_time) {
    constexpr std::uint32_t kErrorInvalidParameter = 87;  // ERROR_INVALID_PARAMETER, as OpenProcess
    return std::unexpected(Error::Win32(kErrorInvalidParameter,
                                        std::format(L"process {}: it has exited", process.pid)));
  }
  return handle;
}

}  // namespace

Result<std::wstring> SystemFiles::ImagePath(const ProcessKey& process) {
  return OpenProcess(process).and_then([](const native::ProcessHandle& handle) {
    return handle.ImagePath().transform(
        [](const std::wstring& path) { return paths::GlobalDrivePath(path); });
  });
}

Result<std::wstring> SystemFiles::MappedPath(const ProcessKey& process, std::uint64_t base) {
  return OpenProcess(process).and_then([base](const native::ProcessHandle& handle) {
    return native::QueryMappedFileName(handle.get(), base).transform([](const std::wstring& nt) {
      return std::wstring(LR"(\\?\GLOBALROOT)").append(nt);
    });
  });
}

Result<void> SystemFiles::WhileLocked(const std::wstring& path, const Held& held) {
  const Result<native::OpenFile> locked =
      native::OpenFile::Open(path, native::OpenFile::Sharing::kRead);
  if (!locked) {
    return std::unexpected(locked.error());
  }
  const Result<paths::FileIdentity> identity = paths::Identify(*locked);
  if (!identity) {
    return std::unexpected(identity.error());
  }
  const Result<std::wstring> name = locked->VolumeName();
  if (!name) {
    return std::unexpected(name.error());
  }
  held({.identity = *identity,
        .name = *name,
        .entry_place_ids = locked->EntryPlaceIds().value_or(true)});
  return {};
}

Result<bool> SystemFiles::SecureProcess(const ProcessKey& process) {
  return OpenProcess(process).and_then([](const native::ProcessHandle& handle) {
    return native::QueryProcessFlags(handle.get()).transform([](const native::ProcessFlags& flags) {
      return flags.secure;
    });
  });
}

namespace {

// What `read` gives for a SystemCalls of `reads`, or why it did not run whole.
template <typename T, typename Read>
[[nodiscard]] Result<T> ReadThrough(workers::ProcessReads& reads, const ProcessKey& process,
                                    const std::stop_token& stop, const Read& read) {
  std::optional<Result<T>> result;
  if (Result<void> run = reads.Run(
          process, [&result, &read](const native::SystemCalls& calls) { result = read(calls); },
          stop);
      !run) {
    return std::unexpected(run.error());
  }
  return *std::move(result);
}

// Whether the process of `handle` is ending: IsProcessDeleting, or an exit time.
[[nodiscard]] bool Ending(const native::ProcessHandle& handle) {
  const Result<native::ProcessFlags> flags = native::QueryProcessFlags(handle.get());
  if (flags && flags->deleting) {
    return true;
  }
  const Result<native::ProcessTimes> times = handle.Times();
  return times && times->exit != 0;
}

}  // namespace

Result<std::vector<ImageMemory>> SystemFiles::ProcessImage(const ProcessKey& process,
                                                           const paths::FileIdentity& file,
                                                           const std::wstring& name,
                                                           const std::stop_token& stop) {
  Result<native::ProcessHandle> handle =
      OpenProcess(process, native::ProcessAccess::kQueryLimitedAndVmRead);
  if (!handle) {
    return std::unexpected(handle.error());
  }
  const Result<native::MappedRegionList> regions = native::ReadMappedRegions(handle->get(), stop);
  if (!regions) {
    return std::unexpected(Ending(*handle) ? detail::ExitedError(L"memory") : regions.error());
  }
  if (regions->cut) {
    // The mapping of the file can be one of those left out.
    constexpr std::uint32_t kErrorNotEnoughQuota = 1816;  // ERROR_NOT_ENOUGH_QUOTA
    return std::unexpected(
        Error::Win32(kErrorNotEnoughQuota, L"memory: the process maps too many files"));
  }
  std::vector<detail::ImageRegion> images_only;
  for (const native::MappedRegion& region : regions->regions) {
    if (region.kind == native::RegionKind::kImage) {
      images_only.push_back({.base = region.base, .size = region.size, .nt_name = region.nt_name});
    }
  }
  const detail::FileMappings mapped = detail::MappingsOf(
      images_only, name, file, [](const std::wstring& path) { return paths::Identify(path); },
      stop);
  auto owned = std::make_shared<native::ProcessHandle>(*std::move(handle));
  const auto image_at = [&owned, &process, &stop, this](std::uint64_t base, bool of_file) {
    return ImageMemory{
        .base = base,
        .read =
            [owned, base, process, stop, reads = reads_](std::uint32_t rva, std::uint32_t size) {
              return ReadThrough<std::vector<std::byte>>(
                  *reads, process, stop,
                  [&owned, range = native::ByteRange{.offset = base + rva, .count = size}](
                      const native::SystemCalls& calls) {
                    return native::ReadProcessRange(owned->get(), range, calls);
                  });
            },
        .mapped = of_file,
        .exited = [owned] { return Ending(*owned); },
        .region = [owned, base](
                      std::uint32_t rva) { return native::QueryRegion(owned->get(), base + rva); }};
  };
  std::vector<ImageMemory> images;
  images.reserve(mapped.bases.size() + 2);
  for (const std::uint64_t base : mapped.bases) {
    images.push_back(image_at(base, true));
  }
  // The base the PEB names, which the process writes, when no mapping of the file is there.
  const Result<std::uint64_t> peb_base = ReadThrough<std::uint64_t>(
      *reads_, process, stop, [&owned](const native::SystemCalls& calls) {
        return native::QueryImageBase(owned->get(), calls);
      });
  if (peb_base && !std::ranges::contains(mapped.bases, *peb_base)) {
    images.push_back(image_at(*peb_base, false));
  } else if (!peb_base && workers::WasGivenUp(peb_base.error())) {
    images.push_back({.read = {}, .mapped = false, .not_read = peb_base.error()});
  }
  if (mapped.left_out) {
    images.push_back({.read = {}, .not_read = mapped.left_out, .left_out = true});
  }
  if (images.empty() && Ending(*owned)) {
    return std::unexpected(detail::ExitedError(L"memory"));
  }
  return images;
}

}  // namespace qi::enrich
