#include "qi/ui/com_security.h"

#include <sddl.h>

#include <expected>
#include <format>
#include <string>

#include "com_callers.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/processes.h"

namespace qi::ui {

Result<wil::unique_hlocal_security_descriptor> ComCallers() {
  const auto user = native::ProcessHandle::Current().User();
  if (!user) {
    return std::unexpected(user.error());
  }
  // COM_RIGHTS_EXECUTE | COM_RIGHTS_EXECUTE_LOCAL (0x3), not the remote ones. The label, no execute
  // up from medium, is what COM checks of a caller's integrity.
  const std::wstring sddl =
      std::format(L"O:BAG:BAD:(A;;0x3;;;{})(A;;0x3;;;SY)(A;;0x3;;;BA)S:(ML;;NX;;;ME)", user->text);
  wil::unique_hlocal_security_descriptor descriptor;
  if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                           descriptor.put(), nullptr) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(
        Error::Win32(error, L"ConvertStringSecurityDescriptorToSecurityDescriptorW"));
  }
  return descriptor;
}

Result<SECURITY_DESCRIPTOR> AbsoluteForm(PSECURITY_DESCRIPTOR callers) {
  SECURITY_DESCRIPTOR absolute{};
  PSID owner = nullptr;
  PSID group = nullptr;
  PACL dacl = nullptr;
  PACL label = nullptr;
  BOOL present = FALSE;
  BOOL labeled = FALSE;
  BOOL defaulted = FALSE;
  if (GetSecurityDescriptorOwner(callers, &owner, &defaulted) == FALSE ||
      GetSecurityDescriptorGroup(callers, &group, &defaulted) == FALSE ||
      GetSecurityDescriptorDacl(callers, &present, &dacl, &defaulted) == FALSE ||
      GetSecurityDescriptorSacl(callers, &labeled, &label, &defaulted) == FALSE ||
      InitializeSecurityDescriptor(&absolute, SECURITY_DESCRIPTOR_REVISION) == FALSE ||
      SetSecurityDescriptorOwner(&absolute, owner, FALSE) == FALSE ||
      SetSecurityDescriptorGroup(&absolute, group, FALSE) == FALSE ||
      SetSecurityDescriptorDacl(&absolute, present, dacl, FALSE) == FALSE ||
      SetSecurityDescriptorSacl(&absolute, labeled, label, FALSE) == FALSE) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"access list of COM callers"));
  }
  if (present == FALSE || dacl == nullptr) {  // Would let every caller in.
    return std::unexpected(Error::Win32(ERROR_INVALID_ACL, L"access list of COM callers"));
  }
  return absolute;
}

namespace {

[[nodiscard]] Result<void> SetSecurity() {
  const Result<wil::unique_hlocal_security_descriptor> callers = ComCallers();
  if (!callers) {
    return std::unexpected(callers.error());
  }
  Result<SECURITY_DESCRIPTOR> absolute = AbsoluteForm(callers->get());
  if (!absolute) {
    return std::unexpected(absolute.error());
  }
  const HRESULT set =
      CoInitializeSecurity(&*absolute, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT,
                           RPC_C_IMP_LEVEL_IDENTIFY, nullptr, kComCapabilities, nullptr);
  if (FAILED(set)) {
    return std::unexpected(Error::HResult(set, L"CoInitializeSecurity"));
  }
  return {};
}

}  // namespace

wil::unique_mta_usage_cookie RestrictCom(const Result<bool>& elevated, LogSink& log) {
  wil::unique_mta_usage_cookie com;
  if (elevated && !*elevated) {
    return com;
  }
  if (!elevated) {
    log.Write(LogLevel::kWarn, L"qinternals",
              L"COM is restricted as in an elevated run: " + elevated.error().ToString());
  }
  // Starts COM without making this thread an apartment.
  const HRESULT started = CoIncrementMTAUsage(com.put());
  const Result<void> set = FAILED(started)
                               ? std::unexpected(Error::HResult(started, L"CoIncrementMTAUsage"))
                               : SetSecurity();
  if (!set) {
    log.Write(LogLevel::kWarn, L"qinternals",
              L"COM keeps its default security: " + set.error().ToString());
  }
  return com;
}

}  // namespace qi::ui
