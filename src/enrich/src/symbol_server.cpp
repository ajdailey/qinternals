#include "qi/enrich/symbol_server.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace qi::enrich {
namespace {

constexpr std::wstring_view kHttps = L"https://";
constexpr std::size_t kMaxFileName = 255;
constexpr wchar_t kFirstPrintable = 0x20;
constexpr wchar_t kDelete = 0x7F;

[[nodiscard]] constexpr bool IsControl(wchar_t c) noexcept {
  return c < kFirstPrintable || c == kDelete;
}

[[nodiscard]] wchar_t Lower(wchar_t c) noexcept {
  return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

// Whether `name`, before its first dot and without trailing spaces, is a reserved device name.
[[nodiscard]] bool IsDeviceName(std::wstring_view name) noexcept {
  std::wstring_view stem = name.substr(0, name.find(L'.'));
  while (stem.ends_with(L' ')) {
    stem.remove_suffix(1);
  }
  const auto starts = [stem](std::wstring_view device) {
    return stem.size() >= device.size() &&
           std::ranges::equal(stem.substr(0, device.size()), device,
                              [](wchar_t a, wchar_t b) { return Lower(a) == b; });
  };
  constexpr std::array<std::wstring_view, 6> kNames{L"con", L"prn",    L"aux",
                                                    L"nul", L"conin$", L"conout$"};
  if (std::ranges::any_of(kNames, [&](std::wstring_view device) {
        return stem.size() == device.size() && starts(device);
      })) {
    return true;
  }
  // COM and LPT with one digit, or a superscript 1, 2 or 3.
  constexpr std::wstring_view kDigits = L"0123456789\u00B9\u00B2\u00B3";
  constexpr std::size_t kPortName = 4;
  return stem.size() == kPortName && (starts(L"com") || starts(L"lpt")) &&
         kDigits.contains(stem.back());
}

}  // namespace

std::optional<ServerUrlProblem> CheckServerUrl(std::wstring_view url) {
  if (url.empty()) {
    return std::nullopt;
  }
  if (url.size() < kHttps.size() ||
      !std::ranges::equal(url.substr(0, kHttps.size()), kHttps,
                          [](wchar_t a, wchar_t b) { return Lower(a) == b; })) {
    return ServerUrlProblem::kNotHttps;
  }
  if (std::ranges::any_of(url, [](wchar_t c) { return IsControl(c) || c == L' ' || c == L'\\'; })) {
    return ServerUrlProblem::kCharacter;
  }
  if (url.contains(L'#')) {
    return ServerUrlProblem::kFragment;
  }
  if (url.contains(L'?')) {
    return ServerUrlProblem::kQuery;
  }
  const std::wstring_view rest = url.substr(kHttps.size());
  const std::wstring_view authority = rest.substr(0, rest.find(L'/'));
  if (authority.contains(L'@')) {
    return ServerUrlProblem::kCredentials;
  }
  if (authority.empty() || authority.starts_with(L':')) {
    return ServerUrlProblem::kNoHost;
  }
  return std::nullopt;
}

std::optional<CacheFolderProblem> CheckCacheFolder(std::wstring_view folder) {
  constexpr std::wstring_view kRoot = L":\\";
  const wchar_t letter = Lower(folder.empty() ? L' ' : folder.front());
  const bool drive = letter >= L'a' && letter <= L'z' && folder.substr(1).starts_with(kRoot);
  if (!drive) {
    return CacheFolderProblem::kNotLocalPath;
  }
  if (std::ranges::any_of(folder, [](wchar_t c) { return IsControl(c) || c == L';'; })) {
    return CacheFolderProblem::kCharacter;
  }
  return std::nullopt;
}

std::wstring KeyText(const pe::PdbReference& reference) {
  const auto byte = [&reference](std::size_t i) {
    return std::to_integer<std::uint32_t>(reference.guid.at(i));
  };
  constexpr unsigned kByteBits = 8;
  const std::uint32_t data1 = byte(0) | (byte(1) << kByteBits) | (byte(2) << (2 * kByteBits)) |
                              (byte(3) << (3 * kByteBits));
  const std::uint32_t data2 = byte(4) | (byte(5) << kByteBits);
  const std::uint32_t data3 = byte(6) | (byte(7) << kByteBits);
  std::wstring key = std::format(L"{:08X}{:04X}{:04X}", data1, data2, data3);
  constexpr std::size_t kData4 = 8;
  for (std::size_t i = kData4; i < reference.guid.size(); ++i) {
    key += std::format(L"{:02X}", byte(i));
  }
  key += std::format(L"{:X}", reference.age);
  return key;
}

bool IsPlainFileName(std::wstring_view name) noexcept {
  constexpr std::wstring_view kRefused = L"\\/:*?\"<>|;#%";
  if (name.empty() || name.size() > kMaxFileName || name == L"." || name == L".." ||
      name.ends_with(L'.') || name.ends_with(L' ')) {
    return false;
  }
  return !IsDeviceName(name) && std::ranges::none_of(name, [kRefused](wchar_t c) {
    return IsControl(c) || kRefused.contains(c);
  });
}

std::wstring HostOf(std::wstring_view server) {
  const std::wstring_view rest = server.substr(std::min(server.size(), kHttps.size()));
  return std::wstring(rest.substr(0, rest.find(L'/')));
}

std::wstring PdbUrl(std::wstring_view server, const PdbKey& pdb) {
  while (server.ends_with(L'/')) {
    server.remove_suffix(1);
  }
  return std::format(L"{}/{}/{}/{}", server, pdb.name, pdb.key, pdb.name);
}

}  // namespace qi::enrich
