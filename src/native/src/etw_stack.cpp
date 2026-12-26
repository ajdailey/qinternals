#include "etw_stack.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace qi::native::detail {
namespace {

// EVENT_EXTENDED_ITEM_STACK_TRACE64 and 32 start with a 64-bit match id.
constexpr std::size_t kMatchIdBytes = 8;

// The bytes of an address in an item of `type`; 0 for an item that is no stack trace.
[[nodiscard]] constexpr std::size_t AddressBytes(USHORT type) noexcept {
  switch (type) {
    case EVENT_HEADER_EXT_TYPE_STACK_TRACE64:
      return sizeof(std::uint64_t);
    case EVENT_HEADER_EXT_TYPE_STACK_TRACE32:
      return sizeof(std::uint32_t);
    default:
      return 0;
  }
}

}  // namespace

EtwStack ReadStack(const EVENT_RECORD& record, EtwStackBuffer& buffer) {
  if (record.ExtendedData == nullptr) {
    return {};
  }
  const std::span<const EVENT_HEADER_EXTENDED_DATA_ITEM> items(record.ExtendedData,
                                                               record.ExtendedDataCount);
  const auto found = std::ranges::find_if(items, [](const EVENT_HEADER_EXTENDED_DATA_ITEM& item) {
    return AddressBytes(item.ExtType) != 0;
  });
  if (found == items.end() || found->DataPtr == 0 || found->DataSize < kMatchIdBytes) {
    return {};
  }
  const std::size_t width = AddressBytes(found->ExtType);
  const std::span<const std::byte> data(
      std::bit_cast<const std::byte*>(static_cast<std::uintptr_t>(found->DataPtr)),
      found->DataSize);
  EtwStack stack;
  std::memcpy(&stack.match, data.data(), kMatchIdBytes);
  const std::span<const std::byte> addresses = data.subspan(kMatchIdBytes);
  const std::size_t count = std::min(addresses.size() / width, buffer.size());
  for (std::size_t i = 0; i < count; ++i) {
    std::uint64_t address = 0;  // Little-endian, as every supported Windows is.
    std::memcpy(&address, addresses.subspan(i * width, width).data(), width);
    buffer.at(i) = address;
  }
  stack.addresses = std::span(buffer).first(count);
  return stack;
}

bool HasOwnSchema(const EVENT_RECORD& record) {
  return record.ExtendedData != nullptr &&
         std::ranges::contains(std::span(record.ExtendedData, record.ExtendedDataCount),
                               EVENT_HEADER_EXT_TYPE_EVENT_SCHEMA_TL,
                               &EVENT_HEADER_EXTENDED_DATA_ITEM::ExtType);
}

std::vector<std::byte> StackFilter(std::span<const std::uint16_t> ids) {
  constexpr std::size_t kIds = offsetof(EVENT_FILTER_EVENT_ID, Events);
  std::vector<std::byte> bytes(kIds + ids.size_bytes());
  bytes.at(offsetof(EVENT_FILTER_EVENT_ID, FilterIn)) = std::byte{1};
  const auto count = static_cast<std::uint16_t>(ids.size());
  std::memcpy(std::span(bytes).subspan(offsetof(EVENT_FILTER_EVENT_ID, Count)).data(), &count,
              sizeof(count));
  std::ranges::copy(std::as_bytes(ids), std::span(bytes).subspan(kIds).begin());
  return bytes;
}

}  // namespace qi::native::detail
