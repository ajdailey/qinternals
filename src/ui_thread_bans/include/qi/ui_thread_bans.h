// Force-included (/FI) into every ui, controllers and apps/qinternals source by
// qi_apply_ui_thread_bans (cmake/QiTargets.cmake). Each Win32 call below can block, and the UI
// thread never blocks, so the identifiers are deprecated: a use is warning C4995, an error under
// /WX. Start the work through a services adapter instead. The pragma matches by name, so a
// QInternals function or method with one of these names fails to compile here too: name it
// differently.
#pragma once

// The declaring headers come first: a declaration after the pragma would itself warn. Order
// matters (winsock2.h before windows.h, windows.h before the rest), so no sorting.
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <evntrace.h>
#include <tlhelp32.h>
#include <wintrust.h>
#include <mscat.h>
#include <softpub.h>
#include <winver.h>
#include <psapi.h>
#include <dbghelp.h>
#include <windns.h>
#include <winhttp.h>
#include <shellapi.h>
#include <winsvc.h>
// clang-format on

// clang-tidy parses with clang, which does not implement #pragma deprecated; MSVC enforces the
// bans.
#ifndef __clang__
// Waits.
#pragma deprecated(WaitForSingleObject, WaitForSingleObjectEx, WaitForMultipleObjects)
#pragma deprecated(WaitForMultipleObjectsEx, SignalObjectAndWait, WaitOnAddress)
#pragma deprecated(SleepConditionVariableCS, SleepConditionVariableSRW)
#pragma deprecated(GetOverlappedResult, GetOverlappedResultEx, Sleep, SleepEx)

// Completion-port and debug-event waits.
#pragma deprecated(GetQueuedCompletionStatus, GetQueuedCompletionStatusEx)
#pragma deprecated(WaitForDebugEvent, WaitForDebugEventEx)

// Files, pipes and modules: any path can be on a slow or disconnected network share.
#pragma deprecated(CreateFileW, CreateFileA, CreateFile2, ReadFile, ReadFileEx, WriteFile)
#pragma deprecated(WriteFileEx, FlushFileBuffers, DeviceIoControl)
#pragma deprecated(GetFinalPathNameByHandleW, GetFinalPathNameByHandleA)
#pragma deprecated(CopyFileW, CopyFileA, CopyFileExW, CopyFileExA, CopyFile2)
#pragma deprecated(MoveFileW, MoveFileA, MoveFileExW, MoveFileExA, DeleteFileW, DeleteFileA)
#pragma deprecated(FindFirstFileW, FindFirstFileA, FindFirstFileExW, FindFirstFileExA)
#pragma deprecated(FindNextFileW, FindNextFileA, GetFileAttributesW, GetFileAttributesA)
#pragma deprecated(GetFileAttributesExW, GetFileAttributesExA)
#pragma deprecated(CreateDirectoryW, CreateDirectoryA, RemoveDirectoryW, RemoveDirectoryA)
#pragma deprecated(GetVolumeInformationW, GetVolumeInformationA, GetVolumeInformationByHandleW)
#pragma deprecated(ReadDirectoryChangesW, ReadDirectoryChangesExW)
#pragma deprecated(CreateFileMappingW, CreateFileMappingA)
#pragma deprecated(ConnectNamedPipe, WaitNamedPipeW, WaitNamedPipeA, CallNamedPipeW)
#pragma deprecated(CallNamedPipeA, TransactNamedPipe)
#pragma deprecated(LoadLibraryW, LoadLibraryA, LoadLibraryExW, LoadLibraryExA)
#pragma deprecated(SHGetFileInfoW, SHGetFileInfoA)

// Version resources.
#pragma deprecated(GetFileVersionInfoSizeW, GetFileVersionInfoSizeA, GetFileVersionInfoW)
#pragma deprecated(GetFileVersionInfoA, GetFileVersionInfoSizeExW, GetFileVersionInfoSizeExA)
#pragma deprecated(GetFileVersionInfoExW, GetFileVersionInfoExA)

// Registry, local and remote.
#pragma deprecated(RegOpenKeyExW, RegOpenKeyExA, RegCreateKeyExW, RegCreateKeyExA)
#pragma deprecated(RegQueryValueExW, RegQueryValueExA, RegGetValueW, RegGetValueA)
#pragma deprecated(RegSetValueExW, RegSetValueExA, RegEnumKeyExW, RegEnumKeyExA)
#pragma deprecated(RegEnumValueW, RegEnumValueA, RegQueryInfoKeyW, RegQueryInfoKeyA)
#pragma deprecated(RegDeleteKeyExW, RegDeleteKeyExA, RegDeleteValueW, RegDeleteValueA)
#pragma deprecated(RegDeleteTreeW, RegDeleteTreeA, RegCopyTreeW, RegCopyTreeA)
#pragma deprecated(RegLoadKeyW, RegLoadKeyA, RegConnectRegistryW, RegConnectRegistryA)
#pragma deprecated(RegNotifyChangeKeyValue)
#pragma deprecated(RegOpenKeyW, RegOpenKeyA, RegCreateKeyW, RegCreateKeyA, RegQueryValueW)
#pragma deprecated(RegQueryValueA, RegSetValueW, RegSetValueA, RegEnumKeyW, RegEnumKeyA)
#pragma deprecated(RegDeleteKeyW, RegDeleteKeyA)

// Services.
#pragma deprecated(OpenSCManagerW, OpenSCManagerA, OpenServiceW, OpenServiceA)
#pragma deprecated(EnumServicesStatusExW, EnumServicesStatusExA, QueryServiceConfigW)
#pragma deprecated(QueryServiceConfigA, QueryServiceConfig2W, QueryServiceConfig2A)
#pragma deprecated(QueryServiceStatusEx, ControlService, StartServiceW, StartServiceA)

// Account names: a lookup can query a domain controller.
#pragma deprecated(LookupAccountSidW, LookupAccountSidA, LookupAccountNameW)
#pragma deprecated(LookupAccountNameA)

// Processes, threads and modules.
#pragma deprecated(OpenProcess, OpenThread, CreateProcessW, CreateProcessA, ReadProcessMemory)
#pragma deprecated(QueryFullProcessImageNameW, QueryFullProcessImageNameA)
#pragma deprecated(CreateToolhelp32Snapshot, Process32FirstW, Process32NextW)
#pragma deprecated(Module32FirstW, Module32NextW, Thread32First, Thread32Next)
// PSAPI: the names are macros for the K32 exports, which the pragma deprecates.
#pragma deprecated(EnumProcesses, EnumProcessModules, EnumProcessModulesEx)
#pragma deprecated(GetModuleFileNameExW, GetModuleFileNameExA, GetModuleBaseNameW)
#pragma deprecated(GetModuleBaseNameA, GetMappedFileNameW, GetMappedFileNameA)
#pragma deprecated(GetProcessImageFileNameW, GetProcessImageFileNameA, GetModuleInformation)
#pragma deprecated(GetProcessMemoryInfo, QueryWorkingSetEx)

// Signatures and certificate chains (revocation fetches go to the network).
#pragma deprecated(WinVerifyTrust, WinVerifyTrustEx, CryptQueryObject)
#pragma deprecated(CertGetCertificateChain, CertVerifyRevocation)
#pragma deprecated(CryptRetrieveObjectByUrlW, CryptRetrieveObjectByUrlA)
#pragma deprecated(CryptCATAdminAcquireContext, CryptCATAdminAcquireContext2)
#pragma deprecated(CryptCATAdminCalcHashFromFileHandle, CryptCATAdminCalcHashFromFileHandle2)
#pragma deprecated(CryptCATAdminEnumCatalogFromHash, CryptCATCatalogInfoFromContext)
#pragma deprecated(CryptCATAdminReleaseContext, CryptCATAdminReleaseCatalogContext)
#pragma deprecated(WTHelperProvDataFromStateData, WTHelperGetProvSignerFromChain)
#pragma deprecated(CertGetNameStringW, CertGetNameStringA)

// Symbols and stacks.
#pragma deprecated(SymInitialize, SymInitializeW, SymLoadModuleEx, SymLoadModuleExW)
#pragma deprecated(SymFromAddr, SymFromAddrW, SymFromName, SymFromNameW, StackWalk64)
#pragma deprecated(StackWalkEx, SymGetLineFromAddr64, SymGetLineFromAddrW64)
#pragma deprecated(SymSetSearchPath, SymSetSearchPathW, SymRefreshModuleList, SymCleanup)
#pragma deprecated(SymEnumSymbols, SymEnumSymbolsW, MiniDumpWriteDump)

// ETW sessions and consumers.
#pragma deprecated(StartTraceW, StartTraceA, ControlTraceW, ControlTraceA, StopTraceW)
#pragma deprecated(StopTraceA, QueryAllTracesW, QueryAllTracesA, EnableTraceEx2)
#pragma deprecated(OpenTraceW, OpenTraceA, ProcessTrace, CloseTrace)

// Name resolution and HTTP.
#pragma deprecated(getaddrinfo, GetAddrInfoW, GetAddrInfoExW, getnameinfo, GetNameInfoW)
#pragma deprecated(gethostbyname, gethostbyaddr, DnsQuery_W, DnsQuery_A, DnsQuery_UTF8)
#pragma deprecated(DnsQueryEx, WinHttpOpen, WinHttpConnect, WinHttpOpenRequest)
#pragma deprecated(WinHttpSendRequest, WinHttpReceiveResponse, WinHttpReadData)
#pragma deprecated(WinHttpWriteData, WinHttpQueryDataAvailable, WinHttpGetProxyForUrl)

// Blocking sockets.
#pragma deprecated(accept, connect, recv, recvfrom, send, sendto, select, WSAAccept)
#pragma deprecated(WSAConnect, WSARecv, WSARecvFrom, WSASend, WSASendTo, WSAPoll)
#pragma deprecated(WSAWaitForMultipleEvents)
#endif  // __clang__

// Controllers build with NOUSER: the USER and COM waits are undeclared there, so a call fails to
// compile. ui builds without it and bans them here; combaseapi.h needs the USER headers, so
// Semgrep rule ui-thread-no-blocking bans CoWaitForMultipleHandles and CoWaitForMultipleObjects.
#ifndef NOUSER
#include <combaseapi.h>

#ifndef __clang__
#pragma deprecated(MsgWaitForMultipleObjects, MsgWaitForMultipleObjectsEx, WaitForInputIdle)
#pragma deprecated(CoWaitForMultipleHandles, CoWaitForMultipleObjects)
#pragma deprecated(SendMessageTimeoutW, SendMessageTimeoutA, BroadcastSystemMessageW)
#endif  // __clang__
#endif
