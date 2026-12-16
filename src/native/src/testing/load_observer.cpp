#include "qi/native/testing/load_observer.h"

#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <cstddef>
#include <expected>
#include <utility>

namespace qi::native::testing {
namespace {

// The notification's types, as Microsoft's documentation of LdrDllNotification gives them: no SDK
// header has them.
constexpr ULONG kLoaded = 1;

struct LoadedData {
  ULONG flags;
  const UNICODE_STRING* full_name;
  const UNICODE_STRING* base_name;
  void* base;
  ULONG size;
};

using Callback = void(CALLBACK*)(ULONG reason, const LoadedData* data, void* context);
using RegisterFn = NTSTATUS(NTAPI*)(ULONG flags, Callback callback, void* context, void** cookie);
using UnregisterFn = NTSTATUS(NTAPI*)(void* cookie);

template <typename Function>
[[nodiscard]] Function Resolve(const char* name) noexcept {
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  return ntdll == nullptr ? nullptr
                          : reinterpret_cast<Function>(
                                reinterpret_cast<void (*)()>(GetProcAddress(ntdll, name)));
}

}  // namespace

struct LoadObserver::State {
  LoadSeen seen;
  UnregisterFn unregister = nullptr;
  void* cookie = nullptr;

  static void CALLBACK OnLoad(ULONG reason, const LoadedData* data, void* context) {
    if (reason == kLoaded) {
      const UNICODE_STRING& name = *data->base_name;
      static_cast<State*>(context)->seen({name.Buffer, name.Length / sizeof(wchar_t)});
    }
  }
};

Result<LoadObserver> LoadObserver::Watch(LoadSeen seen) {
  const auto start = Resolve<RegisterFn>("LdrRegisterDllNotification");
  auto state = std::make_unique<State>();
  state->seen = std::move(seen);
  state->unregister = Resolve<UnregisterFn>("LdrUnregisterDllNotification");
  if (start == nullptr || state->unregister == nullptr) {
    return std::unexpected(Error::Win32(ERROR_PROC_NOT_FOUND, L"ntdll!LdrRegisterDllNotification"));
  }
  if (const NTSTATUS status = start(0, &State::OnLoad, state.get(), &state->cookie); status < 0) {
    return std::unexpected(Error::NtStatus(status, L"LdrRegisterDllNotification"));
  }
  return LoadObserver(std::move(state));
}

LoadObserver::LoadObserver(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
LoadObserver::LoadObserver(LoadObserver&& other) noexcept = default;

LoadObserver::~LoadObserver() {
  if (state_) {
    static_cast<void>(state_->unregister(state_->cookie));
  }
}

}  // namespace qi::native::testing
