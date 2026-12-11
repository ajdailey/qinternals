void Bad(HANDLE handle) {
  // ruleid: nt-calls-in-native
  NtClose(handle);
  // ruleid: nt-calls-in-native
  const NTSTATUS status = ::NtQueryObject(handle, ObjectNameInformation, nullptr, 0, nullptr);
  // ruleid: nt-calls-in-native
  ZwQuerySystemInformation(SystemProcessInformation, nullptr, 0, nullptr);
  // ruleid: nt-calls-in-native
  RtlGetVersion(&info);
}

void Good() {
  // ok: nt-calls-in-native
  const Error error = Error::NtStatus(-1073741790, L"NtQueryObject");
  // ok: nt-calls-in-native
  const auto other = qi::Error::NtStatus(status, L"NtClose");
  // ok: nt-calls-in-native
  const auto name = native::QueryObjectName(handle);
}
