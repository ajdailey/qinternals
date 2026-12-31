#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich::detail {

// kErrorBadExeFormat with `what`.
[[nodiscard]] Error BadImage(std::wstring what);

// A value a relocation table names: pe::Relocation's RVA and width, and how often the table names
// it. The loader adds the base's difference that often.
struct RelocatedValue {
  std::uint32_t rva = 0;
  std::uint32_t times = 1;
  std::uint8_t width = 0;

  friend bool operator==(const RelocatedValue&, const RelocatedValue&) = default;
};

// The relocations of one file, by RVA, each value once. Each table is read and parsed at the first
// call that asks for it, and its result, an error too, is given to every later one: a file can hold
// 16 MiB of them, and a process can map it 1,024 times. Every call names the same file. One thread
// at a time. The values take up to 96 MiB and more, so the owner drops the object after the last
// image (SourceFile::EndImages).
class FileRelocations {
 public:
  // The base relocations; empty without a relocation directory. Fails with the error of the read,
  // and with kErrorBadExeFormat for a directory over 16 MiB, past the end of the file or that does
  // not parse.
  [[nodiscard]] Result<std::span<const RelocatedValue>> Base(const pe::ImageHeaders& headers,
                                                             std::uint64_t file_size,
                                                             const pe::ReadRange& read);
  // The places the file's function override entries name (pe::FunctionOverrideRelocations); empty
  // without a dynamic value relocation table. Fails as Base.
  [[nodiscard]] Result<std::span<const RelocatedValue>> FunctionOverrides(
      const pe::ImageHeaders& headers, std::uint64_t file_size, const pe::ReadRange& read);

 private:
  using Values = Result<std::vector<RelocatedValue>>;

  std::optional<Values> base_;
  std::optional<Values> overrides_;
};

}  // namespace qi::enrich::detail
