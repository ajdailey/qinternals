// Planted: an NT header, a cast, an NT call and a run-time resolution inside native\src.
// nt-headers-in-native, reinterpret-cast-in-native, nt-calls-in-native and
// dynamic-loading-in-native must stay silent here (their directory exclude).
#include <windows.h>
#include <winternl.h>

long NtQuerySystemInformation(int, void*, unsigned long, unsigned long*);

long PlantedNative(void* p) {
  int* q = reinterpret_cast<int*>(p);
  const FARPROC query = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
  return query == nullptr ? 0 : NtQuerySystemInformation(*q, nullptr, 0, nullptr);
}
