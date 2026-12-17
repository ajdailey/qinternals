// The signed files the signature tests read, and their bytes.

#pragma once

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>
// wincrypt.h needs windows.h first.
#include <wincrypt.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <vector>

#include "qi/native/devices.h"
#include "qi/native/symbols.h"
#include "qi/native/system_info.h"
#include "qi/test_support/result_value.h"

namespace qi::native::test {

// Signed in a catalog only, as most programs in System32 are.
[[nodiscard]] inline std::filesystem::path CatalogSignedFile() {
  return std::filesystem::path(test_support::ValueOf(WindowsDirectory()).value_or(std::wstring())) /
         L"System32" / L"cmd.exe";
}

// dbghelp.dll beside the test executable: the pinned file, with a signature of its own.
[[nodiscard]] inline std::filesystem::path EmbeddedSignedFile() {
  return std::filesystem::path(test_support::ValueOf(ExecutableFolder()).value_or(std::wstring())) /
         kDbgHelpFile;
}

[[nodiscard]] inline std::vector<std::byte> ReadWhole(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::byte> bytes(chars.size());
  std::ranges::transform(chars, bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
  return bytes;
}

inline void WriteWhole(const std::filesystem::path& path, std::span<const std::byte> bytes) {
  std::string text(bytes.size(), '\0');
  std::ranges::transform(bytes, text.begin(), [](std::byte b) { return static_cast<char>(b); });
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(text.data(), static_cast<std::streamsize>(text.size()));
}

using unique_hcryptmsg = wil::unique_any<HCRYPTMSG, decltype(&CryptMsgClose), CryptMsgClose>;

// The signer's signature value in the signature `path` holds; empty after a test failure.
[[nodiscard]] inline std::vector<std::byte> SignatureValue(const std::filesystem::path& path) {
  unique_hcryptmsg message;
  if (CryptQueryObject(CERT_QUERY_OBJECT_FILE, path.c_str(),
                       CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED, CERT_QUERY_FORMAT_FLAG_BINARY, 0,
                       nullptr, nullptr, nullptr, nullptr, &message, nullptr) == FALSE) {
    ADD_FAILURE() << "CryptQueryObject: " << GetLastError();
    return {};
  }
  // CMSG_ENCRYPTED_DIGEST: the value alone, with no structure around it.
  DWORD size = 0;
  if (CryptMsgGetParam(message.get(), CMSG_ENCRYPTED_DIGEST, 0, nullptr, &size) == FALSE) {
    ADD_FAILURE() << "CryptMsgGetParam: " << GetLastError();
    return {};
  }
  std::vector<std::byte> value(size);
  if (CryptMsgGetParam(message.get(), CMSG_ENCRYPTED_DIGEST, 0, value.data(), &size) == FALSE) {
    ADD_FAILURE() << "CryptMsgGetParam: " << GetLastError();
    return {};
  }
  value.resize(size);
  return value;
}

}  // namespace qi::native::test
