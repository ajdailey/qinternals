#include "qi/snapshot/dotnet_detector.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/native/files.h"
#include "qi/native/modules.h"
#include "qi/native/processes.h"
#include "qi/native/text.h"
#include "qi/pe/pe_image.h"
#include "qi/workers/process_reads.h"

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kErrorInvalidParameter = 87;  // ERROR_INVALID_PARAMETER, as OpenProcess
constexpr std::uint32_t kErrorInvalidData = 13;       // ERROR_INVALID_DATA
constexpr std::uint32_t kErrorBadPathname = 161;      // ERROR_BAD_PATHNAME
// The DOS, file and optional headers and a full section table fit in 8 KiB.
constexpr std::uint64_t kHeaderBytes = std::uint64_t{8} << 10U;
constexpr std::uint64_t kMostExportBytes = std::uint64_t{16} << 20U;
// Image paths kept; past it every one is dropped and read again.
constexpr std::size_t kMostImages = 1024;
constexpr std::array<std::wstring_view, 2> kRuntimeModules{L"clr.dll", L"coreclr.dll"};
constexpr std::array<std::string_view, 2> kRuntimeExports{"DotNetRuntimeInfo",
                                                          "DotNetRuntimeDebugHeader"};

// Whether `list` holds a runtime module; an error when it lacks one and was not read whole.
[[nodiscard]] Result<bool> HoldsRuntime(const Result<native::LoaderModuleList>& list) {
  if (!list) {
    return std::unexpected(list.error());
  }
  const bool held = std::ranges::any_of(list->modules, [](const native::LoaderModule& module) {
    return std::ranges::any_of(kRuntimeModules, [&module](std::wstring_view name) {
      return native::EqualsIgnoringCase(module.name, name);
    });
  });
  if (!held && list->end != native::LoaderListEnd::kComplete) {
    return std::unexpected(Error::Win32(kErrorInvalidData, L"loader list read stopped early"));
  }
  return held;
}

[[nodiscard]] Error NotLocal(const std::wstring& path) {
  return Error::Win32(kErrorNotSupported, std::format(L"exports of {}: not a local drive", path));
}

}  // namespace

Result<native::FileStamp> FileImageExports::Stamp(const std::wstring& path) {
  return native::OnLocalDrive(path) ? native::QueryFileStamp(path)
                                    : std::unexpected(NotLocal(path));
}

Result<std::vector<std::string>> FileImageExports::Names(const std::wstring& path) {
  if (!native::OnLocalDrive(path)) {
    return std::unexpected(NotLocal(path));
  }
  const Result<std::vector<std::byte>> head = native::ReadFileHead(path, kHeaderBytes);
  if (!head) {
    return std::unexpected(head.error());
  }
  const Result<pe::ImageHeaders> headers = pe::ParseHeaders(*head);
  if (!headers) {
    return std::unexpected(headers.error());
  }
  if (headers->export_directory.rva == 0) {
    return std::vector<std::string>();
  }
  const std::optional<pe::FileRange> range = pe::ExportFileRange(*headers);
  if (!range || range->size > kMostExportBytes) {
    return std::unexpected(
        Error::Win32(kErrorInvalidData, std::format(L"exports of {}: not readable alone", path)));
  }
  const Result<std::vector<std::byte>> block =
      native::ReadFileRange(path, {.offset = range->offset, .count = range->size});
  if (!block) {
    return std::unexpected(block.error());
  }
  return pe::ExportNamesInBlock(*block, *headers);
}

DotNetDetector::DotNetDetector(DotNetSources sources) : sources_(std::move(sources)) {}

Result<bool> DotNetDetector::Detect(const DotNetQuery& query, const std::stop_token& stop) {
  const Result<bool> listed = InLoaderLists(query.process, stop);
  if (listed && *listed) {
    return true;
  }
  const Result<bool> exported = InMainImage(query.image_path);
  if (exported && *exported) {
    return true;
  }
  return listed ? exported : listed;
}

Result<bool> DotNetDetector::InLoaderLists(const ProcessKey& process, const std::stop_token& stop) {
  // Held during the walk: an open handle keeps the PID from reuse.
  const Result<std::unique_ptr<OpenedProcess>> opened =
      sources_.opener->Open(process.pid, native::ProcessAccess::kQueryLimited);
  if (!opened) {
    return std::unexpected(opened.error());
  }
  const Result<std::uint64_t> created = (*opened)->CreateTime();
  if (!created) {
    return std::unexpected(created.error());
  }
  if (*created != process.create_time) {
    return std::unexpected(Error::Win32(
        kErrorInvalidParameter,
        std::format(L"OpenProcess({}): the PID now names another process", process.pid)));
  }
  const native::LoaderLists lists = sources_.loader->Read(process.pid, stop);
  const Result<bool> in_native = HoldsRuntime(lists.native);
  if ((in_native && *in_native) || !lists.wow64) {
    return in_native;
  }
  // A WOW64 process's runtime is in its 32-bit list.
  const Result<bool> in_wow64 = HoldsRuntime(*lists.wow64);
  return in_wow64 && !*in_wow64 ? in_native : in_wow64;
}

Result<bool> DotNetDetector::InMainImage(const Result<std::wstring>& path) {
  if (!path) {
    return std::unexpected(path.error());
  }
  return path->empty() ? Result<bool>(std::unexpected(
                             Error::Win32(kErrorBadPathname, L"main image path not read")))
                       : InExports(*path);
}

Result<bool> DotNetDetector::InExports(const std::wstring& path) {
  // Read first: a file written after it is read again at the next check.
  const Result<native::FileStamp> stamp = sources_.exports->Stamp(path);
  if (!stamp) {
    return std::unexpected(stamp.error());
  }
  {
    const std::scoped_lock lock(mutex_);
    if (const auto found = images_.find(path);
        found != images_.end() && found->second.stamp == *stamp) {
      return found->second.marked;
    }
  }
  const Result<std::vector<std::string>> names = sources_.exports->Names(path);
  if (!names) {
    return std::unexpected(names.error());
  }
  const bool marked = std::ranges::any_of(*names, [](const std::string& name) {
    return std::ranges::contains(kRuntimeExports, std::string_view(name));
  });
  const std::scoped_lock lock(mutex_);
  if (images_.size() >= kMostImages) {
    images_.clear();
  }
  images_.insert_or_assign(path, Image{.stamp = *stamp, .marked = marked});
  return marked;
}

std::unique_ptr<DotNetDetector> MakeDotNetDetector(const native::ProbeReport& report,
                                                   std::shared_ptr<workers::ProcessReads> reads) {
  return std::make_unique<DotNetDetector>(
      DotNetSources{.opener = std::make_unique<NativeProcessOpener>(),
                    .loader = ChooseLoaderWalk(report, std::move(reads)),
                    .exports = std::make_unique<FileImageExports>()});
}

}  // namespace qi::snapshot
