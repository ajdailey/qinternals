#include "qi/common/error.h"

#include <gtest/gtest.h>

namespace qi {
namespace {

TEST(ErrorTest, Win32KeepsCodeAndOperation) {
  const Error error = Error::Win32(5, L"OpenProcess(4242)");
  EXPECT_EQ(error.kind(), ErrorKind::kWin32);
  EXPECT_EQ(error.code(), 5U);
  EXPECT_EQ(error.operation(), L"OpenProcess(4242)");
}

TEST(ErrorTest, NtStatusKeepsTheBitPattern) {
  const Error error = Error::NtStatus(-1073741790, L"NtQueryObject");  // 0xC0000022
  EXPECT_EQ(error.kind(), ErrorKind::kNtStatus);
  EXPECT_EQ(error.code(), 0xC0000022U);
}

TEST(ErrorTest, HResultKeepsTheBitPattern) {
  const Error error = Error::HResult(-2147024891, L"CoCreateInstance");  // 0x80070005
  EXPECT_EQ(error.kind(), ErrorKind::kHResult);
  EXPECT_EQ(error.code(), 0x80070005U);
}

TEST(ErrorTest, ToStringNamesOperationKindAndCode) {
  EXPECT_EQ(Error::Win32(5, L"OpenProcess(4242)").ToString(),
            L"OpenProcess(4242): Win32 error 5 (0x00000005)");
  EXPECT_EQ(Error::NtStatus(-1073741790, L"NtQueryObject").ToString(),
            L"NtQueryObject: NTSTATUS 0xC0000022");
  EXPECT_EQ(Error::HResult(-2147024891, L"CoCreateInstance").ToString(),
            L"CoCreateInstance: HRESULT 0x80070005");
}

TEST(ErrorTest, EqualityComparesEveryField) {
  EXPECT_EQ(Error::Win32(5, L"a"), Error::Win32(5, L"a"));
  EXPECT_NE(Error::Win32(5, L"a"), Error::Win32(6, L"a"));
  EXPECT_NE(Error::Win32(5, L"a"), Error::Win32(5, L"b"));
  EXPECT_NE(Error::Win32(5, L"a"), Error::HResult(5, L"a"));
}

}  // namespace
}  // namespace qi
