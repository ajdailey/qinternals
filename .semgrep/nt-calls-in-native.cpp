void Bad(HANDLE handle) {
  // ruleid: nt-calls-in-native
  NtClose(handle);
  // ruleid: nt-calls-in-native
  const NTSTATUS status = ::NtQueryObject(handle, ObjectNameInformation, nullptr, 0, nullptr);
  // ruleid: nt-calls-in-native
  ZwQuerySystemInformation(SystemProcessInformation, nullptr, 0, nullptr);
  // ruleid: nt-calls-in-native
  RtlGetVersion(&info);
  // ruleid: nt-calls-in-native
  const wil::unique_handle held(NtOpenMock(handle, access));
  // ruleid: nt-calls-in-native
  const Result shown(Wrap(ZwQueryMock(handle)));
  // ruleid: nt-calls-in-native
  Run([status = RtlMock(handle)] { Use(status); });
  // ruleid: nt-calls-in-native
  if (const long failed = NtClose(handle); failed != 0) {
  }
  // ruleid: nt-calls-in-native
  const auto close = &NtClose;
}

void Good() {
  // ok: nt-calls-in-native
  const auto list = std::make_unique<NtProcessList>();
  // ok: nt-calls-in-native
  const auto take = &NtProcessList::Take;
  // ok: nt-calls-in-native
  Log(L"NtClose({})", handle);
  // ok: nt-calls-in-native
  // A comment may name NtClose(.
  // ok: nt-calls-in-native
  const Error error = Error::NtStatus(-1073741790, L"NtQueryObject");
  // ok: nt-calls-in-native
  const auto other = qi::Error::NtStatus(status, L"NtClose");
  // ok: nt-calls-in-native
  const auto name = native::QueryObjectName(handle);
}

// ruleid: nt-calls-in-native
#define QI_MOCK_CLOSE(handle) NtClose(handle)

// ruleid: nt-calls-in-native
const wil::unique_handle kMock(NtOpenMock(kHandle, kAccess));

// ruleid: nt-calls-in-native
Mock::Mock(HANDLE handle) : status_(NtClose(handle)) {}

class NtMockList {
  // ok: nt-calls-in-native
  explicit NtMockList(std::size_t size);
  // ok: nt-calls-in-native
  ~NtMockList();
};

// ok: nt-calls-in-native
Result<int> NtMockList::Take(int count) { return count; }
