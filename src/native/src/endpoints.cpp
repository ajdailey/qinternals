#include "qi/native/endpoints.h"

#include <winsock2.h>
#include <ws2tcpip.h>
// iphlpapi.h needs winsock2.h first.
#include <iphlpapi.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "endpoint_decoders.h"

namespace qi::native {
namespace {

constexpr unsigned kByteBits = 8;
constexpr std::uint32_t kLowByte = 0xFF;
// The first owner buffer: the two pointers and two paths of typical length.
constexpr std::size_t kOwnerBuffer = std::size_t{1} << 10U;
constexpr std::size_t kMaxOwnerBuffer = std::size_t{64} << 10U;
constexpr int kOwnerAttempts = 4;
// A table can grow before the next call: the buffer takes an eighth more than the size reported.
constexpr std::size_t kGrowthDivisor = 8;

// The vector's allocation is aligned for every table and owner structure.
static_assert(alignof(MIB_TCP6TABLE_OWNER_MODULE) <= __STDCPP_DEFAULT_NEW_ALIGNMENT__);
static_assert(alignof(TCPIP_OWNER_MODULE_BASIC_INFO) <= __STDCPP_DEFAULT_NEW_ALIGNMENT__);

[[nodiscard]] const wchar_t* TableName(EndpointFamily family) noexcept {
  switch (family) {
    case EndpointFamily::kTcp4:
      return L"GetExtendedTcpTable(AF_INET)";
    case EndpointFamily::kTcp6:
      return L"GetExtendedTcpTable(AF_INET6)";
    case EndpointFamily::kUdp4:
      return L"GetExtendedUdpTable(AF_INET)";
    case EndpointFamily::kUdp6:
      return L"GetExtendedUdpTable(AF_INET6)";
  }
  return L"endpoint table";
}

[[nodiscard]] DWORD CallTable(EndpointFamily family, std::vector<std::byte>& buffer, DWORD& size) {
  switch (family) {
    case EndpointFamily::kTcp4:
      return GetExtendedTcpTable(buffer.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_MODULE_ALL,
                                 0);
    case EndpointFamily::kTcp6:
      return GetExtendedTcpTable(buffer.data(), &size, FALSE, AF_INET6, TCP_TABLE_OWNER_MODULE_ALL,
                                 0);
    case EndpointFamily::kUdp4:
      return GetExtendedUdpTable(buffer.data(), &size, FALSE, AF_INET, UDP_TABLE_OWNER_MODULE, 0);
    case EndpointFamily::kUdp6:
      return GetExtendedUdpTable(buffer.data(), &size, FALSE, AF_INET6, UDP_TABLE_OWNER_MODULE, 0);
  }
  return ERROR_INVALID_PARAMETER;
}

// The port field of a row: network order in the low 16 bits.
[[nodiscard]] DWORD PortField(std::uint16_t port) noexcept {
  const std::uint32_t value = port;
  return ((value & kLowByte) << kByteBits) | (value >> kByteBits);
}

[[nodiscard]] DWORD V4Field(const IpEndpoint& endpoint) noexcept {
  DWORD value = 0;
  std::memcpy(&value, endpoint.address.data(), sizeof(value));
  return value;
}

void SetStamp(LARGE_INTEGER& stamp, std::uint64_t value) noexcept {
  std::memcpy(&stamp, &value, sizeof(value));
}

template <typename Row>
void SetCommon(Row& row, const EndpointEntry& entry) {
  row.dwOwningPid = entry.pid;
  SetStamp(row.liCreateTimestamp, entry.create_time);
  std::ranges::copy(entry.owner_info, std::ranges::begin(row.OwningModuleInfo));
}

[[nodiscard]] DWORD CallOwner(const EndpointEntry& entry, std::vector<std::byte>& buffer,
                              DWORD& size) {
  switch (entry.family) {
    case EndpointFamily::kTcp4: {
      MIB_TCPROW_OWNER_MODULE row{};
      row.dwState = entry.state;
      row.dwLocalAddr = V4Field(entry.local);
      row.dwLocalPort = PortField(entry.local.port);
      row.dwRemoteAddr = V4Field(entry.remote);
      row.dwRemotePort = PortField(entry.remote.port);
      SetCommon(row, entry);
      return GetOwnerModuleFromTcpEntry(&row, TCPIP_OWNER_MODULE_INFO_BASIC, buffer.data(), &size);
    }
    case EndpointFamily::kTcp6: {
      MIB_TCP6ROW_OWNER_MODULE row{};
      std::ranges::copy(entry.local.address, std::ranges::begin(row.ucLocalAddr));
      row.dwLocalScopeId = entry.local.scope_id;
      row.dwLocalPort = PortField(entry.local.port);
      std::ranges::copy(entry.remote.address, std::ranges::begin(row.ucRemoteAddr));
      row.dwRemoteScopeId = entry.remote.scope_id;
      row.dwRemotePort = PortField(entry.remote.port);
      row.dwState = entry.state;
      SetCommon(row, entry);
      return GetOwnerModuleFromTcp6Entry(&row, TCPIP_OWNER_MODULE_INFO_BASIC, buffer.data(), &size);
    }
    case EndpointFamily::kUdp4: {
      MIB_UDPROW_OWNER_MODULE row{};
      row.dwLocalAddr = V4Field(entry.local);
      row.dwLocalPort = PortField(entry.local.port);
      SetCommon(row, entry);
      return GetOwnerModuleFromUdpEntry(&row, TCPIP_OWNER_MODULE_INFO_BASIC, buffer.data(), &size);
    }
    case EndpointFamily::kUdp6: {
      MIB_UDP6ROW_OWNER_MODULE row{};
      std::ranges::copy(entry.local.address, std::ranges::begin(row.ucLocalAddr));
      row.dwLocalScopeId = entry.local.scope_id;
      row.dwLocalPort = PortField(entry.local.port);
      SetCommon(row, entry);
      return GetOwnerModuleFromUdp6Entry(&row, TCPIP_OWNER_MODULE_INFO_BASIC, buffer.data(), &size);
    }
  }
  return ERROR_INVALID_PARAMETER;
}

// The text a pointer in `buffer` names, up to its terminator inside `buffer`.
[[nodiscard]] Result<std::wstring> TextIn(std::span<const std::byte> buffer, const wchar_t* text) {
  if (text == nullptr) {
    return std::wstring();
  }
  const auto start = std::bit_cast<std::uintptr_t>(buffer.data());
  const auto at = std::bit_cast<std::uintptr_t>(text);
  if (at < start || at - start >= buffer.size()) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_DATA, L"GetOwnerModuleFrom*Entry: a name outside the buffer"));
  }
  std::wstring value;
  for (std::size_t offset = at - start; buffer.size() - offset >= sizeof(wchar_t);
       offset += sizeof(wchar_t)) {
    wchar_t c = 0;
    std::memcpy(&c, buffer.subspan(offset).data(), sizeof(c));
    if (c == L'\0') {
      return value;
    }
    value.push_back(c);
  }
  return std::unexpected(
      Error::Win32(ERROR_INVALID_DATA, L"GetOwnerModuleFrom*Entry: a name without its end"));
}

}  // namespace

Result<EndpointTable> ReadEndpointTable(EndpointFamily family, std::size_t first_buffer) {
  std::vector<std::byte> buffer(std::clamp<std::size_t>(first_buffer, 1, kMaxEndpointBuffer));
  EndpointTable table;
  for (;;) {
    auto size = static_cast<DWORD>(buffer.size());
    const DWORD status = CallTable(family, buffer, size);
    ++table.calls;
    if (status == NO_ERROR) {
      Result<std::vector<EndpointEntry>> rows = detail::DecodeEndpointTable(family, buffer);
      if (!rows) {
        return std::unexpected(
            Error::Win32(rows.error().code(),
                         std::format(L"{}: {}", TableName(family), rows.error().operation())));
      }
      table.rows = *std::move(rows);
      return table;
    }
    const std::size_t needed = size;
    const std::size_t next =
        needed > buffer.size() ? needed + (needed / kGrowthDivisor) : buffer.size() * 2;
    if (status != ERROR_INSUFFICIENT_BUFFER || next > kMaxEndpointBuffer) {
      return std::unexpected(Error::Win32(status, TableName(family)));
    }
    buffer.assign(next, std::byte{0});
  }
}

Result<OwnerModule> ReadOwnerModule(const EndpointEntry& entry) {
  std::vector<std::byte> buffer(kOwnerBuffer);
  for (int attempt = 0; attempt < kOwnerAttempts; ++attempt) {
    auto size = static_cast<DWORD>(buffer.size());
    const DWORD status = CallOwner(entry, buffer, size);
    if (status == NO_ERROR) {
      TCPIP_OWNER_MODULE_BASIC_INFO info{};
      std::memcpy(&info, buffer.data(), sizeof(info));
      Result<std::wstring> name = TextIn(buffer, info.pModuleName);
      if (!name) {
        return std::unexpected(name.error());
      }
      Result<std::wstring> path = TextIn(buffer, info.pModulePath);
      if (!path) {
        return std::unexpected(path.error());
      }
      return OwnerModule{.name = *std::move(name), .path = *std::move(path)};
    }
    if (status != ERROR_INSUFFICIENT_BUFFER || size <= buffer.size() || size > kMaxOwnerBuffer) {
      return std::unexpected(Error::Win32(status, L"GetOwnerModuleFrom*Entry"));
    }
    buffer.assign(size, std::byte{0});
  }
  return std::unexpected(Error::Win32(ERROR_INSUFFICIENT_BUFFER, L"GetOwnerModuleFrom*Entry"));
}

}  // namespace qi::native
