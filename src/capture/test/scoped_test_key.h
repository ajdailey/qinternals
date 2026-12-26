// A registry key of the capture admin test.

#pragma once

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <bit>
#include <format>
#include <random>
#include <string>

namespace qi::capture::test {

// HKCU\Software\QInternalsTest\<random>, deleted with its values when destroyed.
class ScopedTestKey {
 public:
  ScopedTestKey()
      : path_(std::format(L"Software\\QInternalsTest\\capture-{}", std::random_device()())) {
    EXPECT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, path_.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE,
                              nullptr, key_.put(), nullptr),
              ERROR_SUCCESS);
  }
  ScopedTestKey(const ScopedTestKey&) = delete;
  ScopedTestKey& operator=(const ScopedTestKey&) = delete;
  ScopedTestKey(ScopedTestKey&&) = delete;
  ScopedTestKey& operator=(ScopedTestKey&&) = delete;
  ~ScopedTestKey() {
    key_.reset();
    static_cast<void>(RegDeleteTreeW(HKEY_CURRENT_USER, path_.c_str()));
  }

  void SetValue(DWORD value) const {
    const auto bytes = std::bit_cast<std::array<BYTE, sizeof(DWORD)>>(value);
    EXPECT_EQ(RegSetValueExW(key_.get(), L"MockValue", 0, REG_DWORD, bytes.data(),
                             static_cast<DWORD>(bytes.size())),
              ERROR_SUCCESS);
  }
  [[nodiscard]] HKEY get() const noexcept { return key_.get(); }

 private:
  std::wstring path_;
  wil::unique_hkey key_;
};

}  // namespace qi::capture::test
