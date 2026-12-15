// A PEB and loader list laid out in a byte buffer through a PebLoaderOffsets row, read back with
// BufferRemoteMemory: the loader walk's tests build complete, cyclic and torn lists with it.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"

namespace qi::native::testing {

class FakeLoader {
 public:
  static constexpr std::uint64_t kBase = 0x10000;
  static constexpr std::uint64_t kLdr = kBase + 0x100;
  // Each entry, its two names and its LDR_DDAG_NODE fill one slot.
  static constexpr std::uint64_t kSlot = 0x400;
  static constexpr std::uint64_t kFirstSlot = kBase + 0x400;
  static constexpr std::uint32_t kSizeOfImage = 0x1000;
  static constexpr std::uint64_t kFirstDllBase = 0x7FF000000000ULL;
  static constexpr std::uint64_t kDllBaseStep = 0x100000;
  // Where in a slot the full name, the base name and the LDR_DDAG_NODE are.
  static constexpr std::uint64_t kFullNameAt = kSlot / 2;
  static constexpr std::uint64_t kBaseNameAt = kSlot * 5 / 8;
  static constexpr std::uint64_t kNodeAt = kSlot * 3 / 4;

  FakeLoader(const layouts::PebLoaderOffsets& offsets, layouts::ProcessWidth width,
             std::size_t entries)
      : offsets_(offsets),
        width_(width),
        bytes_(static_cast<std::size_t>(kFirstSlot - kBase + (kSlot * entries))) {
    WritePointer(kBase + offsets_.peb_ldr, kLdr);
    const std::uint64_t head = Head();
    std::uint64_t previous = head;
    for (std::size_t i = 0; i < entries; ++i) {
      const std::uint64_t entry = Entry(i);
      const std::uint64_t next = i + 1 < entries ? Entry(i + 1) : head;
      WritePointer(entry, next);                      // Flink
      WritePointer(entry + PointerSize(), previous);  // Blink
      WritePointer(entry + offsets_.entry_dll_base, DllBase(i));
      WriteValue<std::uint32_t>(entry + offsets_.entry_size_of_image, kSizeOfImage);
      WriteName(entry, offsets_.entry_full_name, kFullNameAt, L"C:\\mock\\module.dll");
      WriteName(entry, offsets_.entry_base_name, kBaseNameAt, L"module.dll");
      const std::uint64_t node = entry + kNodeAt;
      WritePointer(entry + offsets_.entry_ddag_node, node);
      WriteValue<std::uint32_t>(node + offsets_.ddag_load_count, static_cast<std::uint32_t>(i + 1));
      previous = entry;
    }
    WritePointer(head, entries > 0 ? Entry(0) : head);
    WritePointer(head + PointerSize(), previous);
  }

  [[nodiscard]] static std::uint64_t Entry(std::size_t index) {
    return kFirstSlot + (kSlot * index);
  }
  [[nodiscard]] static std::uint64_t DllBase(std::size_t index) {
    return kFirstDllBase + (kDllBaseStep * index);
  }
  [[nodiscard]] std::uint64_t Head() const { return kLdr + offsets_.ldr_in_load_order; }
  [[nodiscard]] std::uint64_t PointerSize() const {
    return width_ == layouts::ProcessWidth::kWow64 ? sizeof(std::uint32_t) : sizeof(std::uint64_t);
  }

  // A pointer field: 8 bytes, or 4 for WOW64.
  void WritePointer(std::uint64_t address, std::uint64_t value) {
    if (width_ == layouts::ProcessWidth::kWow64) {
      WriteValue<std::uint32_t>(address, static_cast<std::uint32_t>(value));
    } else {
      WriteValue<std::uint64_t>(address, value);
    }
  }

  template <typename T>
  void WriteValue(std::uint64_t address, T value) {
    Write(address, std::as_bytes(std::span(&value, 1)));
  }

  [[nodiscard]] std::span<const std::byte> bytes() const { return bytes_; }

 private:
  // The UNICODE_STRING at `field` of `entry`, its text `at` bytes into the entry's slot.
  void WriteName(std::uint64_t entry, std::uint32_t field, std::uint64_t at,
                 const std::wstring& text) {
    const auto length = static_cast<std::uint16_t>(text.size() * sizeof(wchar_t));
    WriteValue<std::uint16_t>(entry + field, length);
    WriteValue<std::uint16_t>(entry + field + 2, length);
    WritePointer(entry + field + PointerSize(), entry + at);
    Write(entry + at, std::as_bytes(std::span(text)));
  }

  void Write(std::uint64_t address, std::span<const std::byte> source) {
    std::ranges::copy(source,
                      std::span(bytes_).subspan(static_cast<std::size_t>(address - kBase)).begin());
  }

  layouts::PebLoaderOffsets offsets_;
  layouts::ProcessWidth width_;
  std::vector<std::byte> bytes_;
};

}  // namespace qi::native::testing
