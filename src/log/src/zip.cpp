#include "qi/log/zip.h"

#include <array>
#include <expected>
#include <limits>

namespace qi::log {
namespace {

constexpr std::uint32_t kPolynomial = 0xEDB88320U;
constexpr std::uint32_t kCrcInitial = 0xFFFFFFFFU;
constexpr std::uint32_t kLocalHeader = 0x04034B50U;
constexpr std::uint32_t kCentralHeader = 0x02014B50U;
constexpr std::uint32_t kEndOfCentral = 0x06054B50U;
constexpr std::uint16_t kVersionNeeded = 20;  // 2.0: stored entries, folders.
constexpr std::uint16_t kUtf8Names = 0x0800;  // General purpose flag bit 11.
constexpr std::uint16_t kDosYearBase = 1980;
constexpr unsigned kBitsPerByte = 8;
constexpr unsigned kByteMask = 0xFF;
constexpr unsigned kDosYearShift = 9;
constexpr unsigned kDosMonthShift = 5;
constexpr unsigned kDosHourShift = 11;
constexpr unsigned kDosMinuteShift = 5;
constexpr std::uint64_t kMaxArchive = std::numeric_limits<std::uint32_t>::max();
constexpr std::size_t kMaxEntries = std::numeric_limits<std::uint16_t>::max();
constexpr std::size_t kTableSize = 256;
constexpr std::uint32_t kLowHalf = 0xFFFFU;

[[nodiscard]] constexpr std::array<std::uint32_t, kTableSize> CrcTable() noexcept {
  std::array<std::uint32_t, kTableSize> table{};
  for (std::uint32_t i = 0; i < table.size(); ++i) {
    std::uint32_t value = i;
    for (unsigned bit = 0; bit < kBitsPerByte; ++bit) {
      value = (value & 1U) != 0 ? (value >> 1U) ^ kPolynomial : value >> 1U;
    }
    table.at(i) = value;
  }
  return table;
}

constexpr std::array<std::uint32_t, kTableSize> kCrcTable = CrcTable();

class Writer {
 public:
  void U16(std::uint16_t value) {
    bytes_.push_back(static_cast<std::byte>(value & kByteMask));
    bytes_.push_back(static_cast<std::byte>(value >> kBitsPerByte));
  }
  void U32(std::uint32_t value) {
    U16(static_cast<std::uint16_t>(value & kLowHalf));
    U16(static_cast<std::uint16_t>(value >> (2 * kBitsPerByte)));
  }
  void Bytes(std::span<const std::byte> data) {
    bytes_.insert(bytes_.end(), data.begin(), data.end());
  }
  [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
  [[nodiscard]] std::vector<std::byte> Take() noexcept { return std::move(bytes_); }

 private:
  std::vector<std::byte> bytes_;
};

struct EntryFields {
  const ZipEntry* entry = nullptr;
  std::uint32_t crc = 0;
  std::uint32_t size = 0;
  std::uint32_t offset = 0;
  std::uint16_t name_size = 0;
};

}  // namespace

std::uint32_t Crc32(std::span<const std::byte> bytes) noexcept {
  std::uint32_t crc = kCrcInitial;
  for (const std::byte b : bytes) {
    crc = kCrcTable.at((crc ^ static_cast<std::uint32_t>(b)) & kByteMask) ^ (crc >> kBitsPerByte);
  }
  return crc ^ kCrcInitial;
}

Result<std::vector<std::byte>> BuildStoredZip(std::span<const ZipEntry> entries,
                                              const native::LocalTime& time) {
  constexpr std::uint32_t kTooLarge = 223;  // ERROR_FILE_TOO_LARGE
  std::uint64_t total = 0;
  for (const ZipEntry& entry : entries) {
    if (entry.name.size() > std::numeric_limits<std::uint16_t>::max()) {
      return std::unexpected(Error::Win32(kTooLarge, L"zip entry name"));
    }
    // Local header, name and data, central header and name.
    constexpr std::uint64_t kHeaders = 30 + 46;
    total += kHeaders + 2 * entry.name.size() + entry.data.size();
  }
  if (entries.size() >= kMaxEntries || total >= kMaxArchive) {
    return std::unexpected(Error::Win32(kTooLarge, L"zip archive"));
  }
  const auto year =
      static_cast<std::uint16_t>(time.year >= kDosYearBase ? time.year - kDosYearBase : 0);
  const auto dos_date = static_cast<std::uint16_t>((year << kDosYearShift) |
                                                   (time.month << kDosMonthShift) | time.day);
  const auto dos_time = static_cast<std::uint16_t>(
      (time.hour << kDosHourShift) | (time.minute << kDosMinuteShift) | (time.second / 2));

  Writer out;
  std::vector<EntryFields> fields;
  fields.reserve(entries.size());
  for (const ZipEntry& entry : entries) {
    const EntryFields entry_fields{.entry = &entry,
                                   .crc = Crc32(entry.data),
                                   .size = static_cast<std::uint32_t>(entry.data.size()),
                                   .offset = static_cast<std::uint32_t>(out.size()),
                                   .name_size = static_cast<std::uint16_t>(entry.name.size())};
    out.U32(kLocalHeader);
    out.U16(kVersionNeeded);
    out.U16(kUtf8Names);
    out.U16(0);  // Stored.
    out.U16(dos_time);
    out.U16(dos_date);
    out.U32(entry_fields.crc);
    out.U32(entry_fields.size);  // Compressed size.
    out.U32(entry_fields.size);
    out.U16(entry_fields.name_size);
    out.U16(0);  // Extra field length.
    out.Bytes(std::as_bytes(std::span(entry.name)));
    out.Bytes(entry.data);
    fields.push_back(entry_fields);
  }
  const auto central_offset = static_cast<std::uint32_t>(out.size());
  for (const EntryFields& entry_fields : fields) {
    out.U32(kCentralHeader);
    out.U16(kVersionNeeded);  // Version made by: MS-DOS host, 2.0.
    out.U16(kVersionNeeded);
    out.U16(kUtf8Names);
    out.U16(0);  // Stored.
    out.U16(dos_time);
    out.U16(dos_date);
    out.U32(entry_fields.crc);
    out.U32(entry_fields.size);
    out.U32(entry_fields.size);
    out.U16(entry_fields.name_size);
    out.U16(0);  // Extra field length.
    out.U16(0);  // Comment length.
    out.U16(0);  // Disk number.
    out.U16(0);  // Internal attributes.
    out.U32(0);  // External attributes.
    out.U32(entry_fields.offset);
    out.Bytes(std::as_bytes(std::span(entry_fields.entry->name)));
  }
  const auto central_size = static_cast<std::uint32_t>(out.size() - central_offset);
  const auto count = static_cast<std::uint16_t>(entries.size());
  out.U32(kEndOfCentral);
  out.U16(0);  // This disk.
  out.U16(0);  // Disk with the central directory.
  out.U16(count);
  out.U16(count);
  out.U32(central_size);
  out.U32(central_offset);
  out.U16(0);  // Comment length.
  return out.Take();
}

}  // namespace qi::log
