#pragma once

// The access list and owner of a file or folder by path, as SDDL. The test links advapi32.

#include <wil/resource.h>
#include <windows.h>
// aclapi.h and sddl.h need windows.h first.
#include <aclapi.h>
#include <sddl.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace qi::test_support {

// One entry of an SDDL access list: (type;flags;rights;;;trustee).
struct AclEntry {
  std::wstring type;
  std::wstring flags;
  std::wstring rights;
  std::wstring trustee;

  // Whether the entry came from the folder above; the flags are pairs of letters.
  [[nodiscard]] bool inherited() const {
    for (std::size_t i = 0; i + 1 < flags.size(); i += 2) {
      if (std::wstring_view(flags).substr(i, 2) == L"ID") {
        return true;
      }
    }
    return false;
  }
  friend bool operator==(const AclEntry&, const AclEntry&) = default;
};

// The entries of `path`'s access list; empty when it cannot be read.
[[nodiscard]] inline std::vector<AclEntry> EntriesOf(const std::filesystem::path& path) {
  wil::unique_hlocal descriptor;
  wil::unique_hlocal_string text;
  if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                            nullptr, nullptr, nullptr, descriptor.put()) != ERROR_SUCCESS ||
      ConvertSecurityDescriptorToStringSecurityDescriptorW(
          descriptor.get(), SDDL_REVISION_1, DACL_SECURITY_INFORMATION, text.put(), nullptr) == 0) {
    return {};
  }
  constexpr std::size_t kFields = 6;
  std::vector<AclEntry> entries;
  std::wstring_view rest(text.get());
  for (std::size_t open = rest.find(L'('); open != std::wstring_view::npos;
       open = rest.find(L'(')) {
    const std::size_t close = rest.find(L')', open);
    if (close == std::wstring_view::npos) {
      return {};
    }
    std::wstring_view entry = rest.substr(open + 1, close - open - 1);
    std::vector<std::wstring> fields;
    for (std::size_t end = entry.find(L';'); end != std::wstring_view::npos;
         end = entry.find(L';')) {
      fields.emplace_back(entry.substr(0, end));
      entry.remove_prefix(end + 1);
    }
    fields.emplace_back(entry);
    fields.resize(kFields);
    entries.push_back({.type = fields.at(0),
                       .flags = fields.at(1),
                       .rights = fields.at(2),
                       .trustee = fields.at(kFields - 1)});
    rest.remove_prefix(close + 1);
  }
  return entries;
}

// The SID of `path`'s owner; empty when it cannot be read.
[[nodiscard]] inline std::wstring OwnerOf(const std::filesystem::path& path) {
  PSID owner = nullptr;
  wil::unique_hlocal descriptor;
  wil::unique_hlocal_string sid;
  if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner,
                            nullptr, nullptr, nullptr, descriptor.put()) != ERROR_SUCCESS ||
      ConvertSidToStringSidW(owner, sid.put()) == 0) {
    return {};
  }
  return sid.get();
}

// Gives `path` the access list `sddl` ("D:..."), protected from the folder above, and its owner
// when `sddl` names one.
[[nodiscard]] inline bool SetSecurity(const std::filesystem::path& path, const std::wstring& sddl) {
  wil::unique_hlocal_security_descriptor descriptor;
  PSID owner = nullptr;
  PACL dacl = nullptr;
  BOOL present = FALSE;
  BOOL defaulted = FALSE;
  if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                           descriptor.put(), nullptr) == 0 ||
      GetSecurityDescriptorOwner(descriptor.get(), &owner, &defaulted) == 0 ||
      GetSecurityDescriptorDacl(descriptor.get(), &present, &dacl, &defaulted) == 0 ||
      present == FALSE) {
    return false;
  }
  std::wstring name = path.wstring();
  const SECURITY_INFORMATION what = DACL_SECURITY_INFORMATION |
                                    PROTECTED_DACL_SECURITY_INFORMATION |
                                    (owner != nullptr ? OWNER_SECURITY_INFORMATION : 0UL);
  return SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, what, owner, nullptr, dacl, nullptr) ==
         ERROR_SUCCESS;
}

}  // namespace qi::test_support
