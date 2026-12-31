// RestrictCom in children, since Windows takes a process's COM security once: who may call, and
// which classes unmarshal.

#include "qi/ui/com_security.h"

#include <gtest/gtest.h>
#include <objidl.h>
#include <sddl.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <string>

#include "com_callers.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/processes.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/recording_log_sink.h"

namespace qi::ui {
namespace {

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
template <typename Interface>
using ComObject =
    Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                 Interface>;

constexpr std::chrono::milliseconds kBound{60000};
constexpr const wchar_t* kFailed = L"WARN COM keeps its default security: ";
constexpr const wchar_t* kUnknown = L"WARN COM is restricted as in an elevated run: ";

[[nodiscard]] Result<std::wstring> TextOf(PSECURITY_DESCRIPTOR descriptor) {
  wil::unique_hlocal_string text;
  if (ConvertSecurityDescriptorToStringSecurityDescriptorW(
          descriptor, SDDL_REVISION_1,
          OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
              LABEL_SECURITY_INFORMATION,
          text.put(), nullptr) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"descriptor text"));
  }
  return std::wstring(text.get());
}

// Both descriptors go through the same conversion, so the rights are spelled alike.
TEST(ComSecurityTest, TheUserSystemAndAdministratorsMayCallFromMediumIntegrity) {
  const auto user = native::ProcessHandle::Current().User();
  ASSERT_TRUE(user) << user.error().ToString();
  const std::wstring list =
      std::format(L"O:BAG:BAD:(A;;0x3;;;{})(A;;0x3;;;SY)(A;;0x3;;;BA)S:(ML;;NX;;;ME)", user->text);
  wil::unique_hlocal_security_descriptor expected;
  ASSERT_NE(ConvertStringSecurityDescriptorToSecurityDescriptorW(list.c_str(), SDDL_REVISION_1,
                                                                 expected.put(), nullptr),
            FALSE);
  const auto callers = ComCallers();
  ASSERT_TRUE(callers) << callers.error().ToString();
  EXPECT_EQ(TextOf(callers->get()), TextOf(expected.get()));
}

// What CoInitializeSecurity is given: COM has no call that reads its setting back.
TEST(ComSecurityTest, ComIsGivenTheWholeDescriptorWithItsLabel) {
  const auto callers = ComCallers();
  ASSERT_TRUE(callers) << callers.error().ToString();
  auto absolute = AbsoluteForm(callers->get());
  ASSERT_TRUE(absolute) << absolute.error().ToString();
  const auto given = TextOf(&*absolute);
  EXPECT_EQ(given, TextOf(callers->get()));
  EXPECT_TRUE(given.value_or(std::wstring()).contains(L"(ML;;NX;;;ME)"));
}

[[nodiscard]] HRESULT SetAgain() {
  return CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT,
                              RPC_C_IMP_LEVEL_IDENTIFY, nullptr, EOAC_NONE, nullptr);
}

TEST(ComSecurityTest, DISABLED_FirstCallChild) {
  test_support::RecordingLogSink log;
  const auto com = RestrictCom(true, log);
  EXPECT_TRUE(com);
  EXPECT_EQ(log.Count(kFailed), 0U);
  EXPECT_EQ(SetAgain(), RPC_E_TOO_LATE) << "the setting was not taken";
  // Too late for a second: logged, and the program goes on.
  static_cast<void>(RestrictCom(true, log));
  EXPECT_EQ(log.Count(kFailed), 1U);
}

TEST(ComSecurityTest, DISABLED_UnknownRightsChild) {
  test_support::RecordingLogSink log;
  const auto com =
      RestrictCom(std::unexpected(Error::Win32(ERROR_ACCESS_DENIED, L"mock query")), log);
  EXPECT_TRUE(com);
  EXPECT_EQ(log.Count(kUnknown), 1U);
  EXPECT_EQ(SetAgain(), RPC_E_TOO_LATE) << "COM was left open";
}

// --- A class with a marshaler of its own, which no registry key names. ---

constexpr CLSID kMockClass{.Data1 = 0x6D0C4B1E,
                           .Data2 = 0x3A52,
                           .Data3 = 0x4E0B,
                           .Data4 = {0x9A, 0x11, 0x5C, 0x27, 0x8E, 0x40, 0xD3, 0x01}};

class OwnMarshaler final : public ComObject<IMarshal> {
 public:
  explicit OwnMarshaler(int& unmarshaled) noexcept : unmarshaled_(&unmarshaled) {}

  IFACEMETHODIMP GetUnmarshalClass(REFIID /*iid*/, void* /*object*/, DWORD /*context*/,
                                   void* /*reserved*/, DWORD /*flags*/, CLSID* id) override {
    *id = kMockClass;
    return S_OK;
  }
  IFACEMETHODIMP GetMarshalSizeMax(REFIID /*iid*/, void* /*object*/, DWORD /*context*/,
                                   void* /*reserved*/, DWORD /*flags*/, DWORD* size) override {
    *size = 0;
    return S_OK;
  }
  IFACEMETHODIMP MarshalInterface(IStream* /*stream*/, REFIID /*iid*/, void* /*object*/,
                                  DWORD /*context*/, void* /*reserved*/, DWORD /*flags*/) override {
    return S_OK;
  }
  IFACEMETHODIMP UnmarshalInterface(IStream* /*stream*/, REFIID iid, void** object) override {
    ++*unmarshaled_;
    return QueryInterface(iid, object);
  }
  IFACEMETHODIMP ReleaseMarshalData(IStream* /*stream*/) override { return S_OK; }
  IFACEMETHODIMP DisconnectObject(DWORD /*reserved*/) override { return S_OK; }

 private:
  int* unmarshaled_;
};

class MarshalerFactory final : public ComObject<IClassFactory> {
 public:
  explicit MarshalerFactory(int& unmarshaled) noexcept : unmarshaled_(&unmarshaled) {}

  IFACEMETHODIMP CreateInstance(IUnknown* /*outer*/, REFIID iid, void** object) override {
    const auto made = Make<OwnMarshaler>(*unmarshaled_);
    return made ? made->QueryInterface(iid, object) : E_OUTOFMEMORY;
  }
  IFACEMETHODIMP LockServer(BOOL /*lock*/) override { return S_OK; }

 private:
  int* unmarshaled_;
};

// Marshals an object of kMockClass and reads it back in this process, whose COM has started: how
// often the class unmarshaled.
[[nodiscard]] int UnmarshalOwnClass() {
  int unmarshaled = 0;
  const ComPtr<MarshalerFactory> factory = Make<MarshalerFactory>(unmarshaled);
  const ComPtr<OwnMarshaler> object = Make<OwnMarshaler>(unmarshaled);
  wil::unique_com_class_object_cookie registered;
  EXPECT_EQ(CoRegisterClassObject(kMockClass, factory.Get(), CLSCTX_INPROC_SERVER,
                                  REGCLS_MULTIPLEUSE, registered.put()),
            S_OK);
  ComPtr<IStream> stream;
  EXPECT_EQ(CreateStreamOnHGlobal(nullptr, TRUE, &stream), S_OK);
  if (!stream || !object) {
    ADD_FAILURE() << "no stream or object";
    return -1;
  }
  EXPECT_EQ(CoMarshalInterface(stream.Get(), __uuidof(IUnknown), object.Get(), MSHCTX_LOCAL,
                               nullptr, MSHLFLAGS_NORMAL),
            S_OK);
  constexpr LARGE_INTEGER kStart{.QuadPart = 0};
  EXPECT_EQ(stream->Seek(kStart, STREAM_SEEK_SET, nullptr), S_OK);
  ComPtr<IUnknown> read;
  const HRESULT got = CoUnmarshalInterface(stream.Get(), IID_PPV_ARGS(&read));
  EXPECT_EQ(SUCCEEDED(got), unmarshaled != 0) << got;
  return unmarshaled;
}

TEST(ComSecurityTest, DISABLED_RestrictedMarshalChild) {
  test_support::RecordingLogSink log;
  const auto com = RestrictCom(true, log);
  EXPECT_EQ(UnmarshalOwnClass(), 0) << "a class that Windows does not list ran";
}

// The control: an unelevated run, where the same class does unmarshal.
TEST(ComSecurityTest, DISABLED_DefaultMarshalChild) {
  test_support::RecordingLogSink log;
  EXPECT_FALSE(RestrictCom(false, log));
  wil::unique_mta_usage_cookie com;
  ASSERT_EQ(CoIncrementMTAUsage(com.put()), S_OK);
  EXPECT_EQ(UnmarshalOwnClass(), 1);
}

void ExpectChildPasses(const wchar_t* name) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"ComSecurityTest", name), kBound);
  ASSERT_TRUE(child) << child.error().ToString();
  EXPECT_EQ(child->exit_code, 0U) << child->output;
}

TEST(ComSecurityTest, TheFirstCallSetsItAndALaterOneIsLogged) {
  ExpectChildPasses(L"FirstCallChild");
}

TEST(ComSecurityTest, UnknownRightsCountAsElevated) { ExpectChildPasses(L"UnknownRightsChild"); }

TEST(ComSecurityTest, OnlyARestrictedRunRefusesAnUnlistedMarshaler) {
  ExpectChildPasses(L"RestrictedMarshalChild");
  ExpectChildPasses(L"DefaultMarshalChild");
}

}  // namespace
}  // namespace qi::ui
