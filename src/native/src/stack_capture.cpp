#include "qi/native/stack_capture.h"

#include <wil/resource.h>
#include <windows.h>
// psapi.h needs windows.h first.
#include <psapi.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "process_memory.h"
#include "qi/native/system_info.h"

namespace qi::native {
namespace {

constexpr std::size_t kInitialModules = 256;
constexpr std::size_t kModuleSlack = 16;  // Room for modules loaded between two list calls.
constexpr std::size_t kInitialNameLength = 64;

// A module and its function table, which RtlVirtualUnwind takes entries of.
struct Module {
  std::uintptr_t base = 0;
  std::uintptr_t end = 0;
  PRUNTIME_FUNCTION functions = nullptr;  // Sorted by BeginAddress, as the PE format requires.
  std::size_t function_count = 0;
  std::wstring name;
};

template <typename T>
[[nodiscard]] Result<T> ReadSelf(std::uintptr_t address) {
  T value{};
  if (Result<void> read = ReadProcessBytes(GetCurrentProcess(), address,
                                           std::as_writable_bytes(std::span(&value, 1)));
      !read) {
    return std::unexpected(read.error());
  }
  return value;
}

// The function table of the image at `base`: the exception directory, read from the headers.
// Nothing when a header does not read or does not match this build's image format.
void ReadFunctionTable(Module& module) {
  const Result<IMAGE_DOS_HEADER> dos = ReadSelf<IMAGE_DOS_HEADER>(module.base);
  if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
    return;
  }
  const Result<IMAGE_NT_HEADERS> nt =
      ReadSelf<IMAGE_NT_HEADERS>(module.base + static_cast<std::uintptr_t>(dos->e_lfanew));
  if (!nt || nt->Signature != IMAGE_NT_SIGNATURE ||
      nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC ||
      nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) {
    return;
  }
  const IMAGE_DATA_DIRECTORY directory =
      std::to_array(nt->OptionalHeader.DataDirectory).at(IMAGE_DIRECTORY_ENTRY_EXCEPTION);
  const std::uintptr_t size = module.end - module.base;
  if (directory.VirtualAddress == 0 || directory.VirtualAddress >= size ||
      directory.Size > size - directory.VirtualAddress) {
    return;
  }
  module.functions = std::bit_cast<PRUNTIME_FUNCTION>(module.base + directory.VirtualAddress);
  module.function_count = directory.Size / sizeof(RUNTIME_FUNCTION);
}

// The file name of `module` (K32GetModuleBaseNameW, any length).
[[nodiscard]] std::wstring BaseName(HMODULE module) {
  std::wstring name(kInitialNameLength, L'\0');
  for (;;) {
    const DWORD length = K32GetModuleBaseNameW(GetCurrentProcess(), module, name.data(),
                                               static_cast<DWORD>(name.size()));
    if (length == 0) {
      return L"?";
    }
    if (length < name.size() - 1) {
      name.resize(length);
      return name;
    }
    name.resize(name.size() * 2);
  }
}

[[nodiscard]] const Module* FindModule(std::span<const Module> modules,
                                       std::uintptr_t address) noexcept {
  const auto after = std::ranges::upper_bound(modules, address, {}, &Module::base);
  if (after == modules.begin()) {
    return nullptr;
  }
  const Module& module = *std::prev(after);
  return address < module.end ? &module : nullptr;
}

#if defined(_M_X64)

[[nodiscard]] DWORD64 ProgramCounter(const CONTEXT& context) noexcept { return context.Rip; }
[[nodiscard]] DWORD64 StackPointer(const CONTEXT& context) noexcept { return context.Rsp; }

// UnwindData bit 0 marks an entry that points at the entry to use (RUNTIME_FUNCTION_INDIRECT).
constexpr DWORD kIndirectEntry = 0x1;

[[nodiscard]] bool Contains(const Module& /*module*/, const RUNTIME_FUNCTION& function,
                            DWORD rva) noexcept {
  return rva < function.EndAddress;
}

[[nodiscard]] PRUNTIME_FUNCTION Resolve(const Module& module, RUNTIME_FUNCTION& function) noexcept {
  // BeginAddress, EndAddress, then the UnwindInfoAddress and UnwindData union.
  const DWORD unwind = std::get<2>(std::bit_cast<std::array<DWORD, 3>>(function));
  if ((unwind & kIndirectEntry) == 0) {
    return &function;
  }
  return std::bit_cast<PRUNTIME_FUNCTION>(module.base +
                                          static_cast<std::uintptr_t>(unwind & ~kIndirectEntry));
}

// Only the innermost frame can be a leaf, with its return address at the stack pointer. A later
// frame with no entry is in a module missing from the map: the walk stops there.
[[nodiscard]] bool UnwindLeaf(CONTEXT& context, bool innermost) noexcept {
  if (!innermost) {
    return false;
  }
  context.Rip = *std::bit_cast<const DWORD64*>(static_cast<std::uintptr_t>(context.Rsp));
  context.Rsp += sizeof(DWORD64);
  return true;
}

#elif defined(_M_ARM64)

[[nodiscard]] DWORD64 ProgramCounter(const CONTEXT& context) noexcept { return context.Pc; }
[[nodiscard]] DWORD64 StackPointer(const CONTEXT& context) noexcept { return context.Sp; }

constexpr DWORD kInstructionSize = 4;
constexpr DWORD kXdataFunctionLength = 0x3FFFF;  // Bits 0-17 of the first .xdata word.
// The second word of an entry, a union: Flag in bits 0-1, FunctionLength in bits 2-12; with Flag 0
// the whole word is the .xdata RVA (UnwindData). Decoded by mask, not through the union.
constexpr DWORD kFlagMask = 0x3;
constexpr int kFunctionLengthShift = 2;
constexpr DWORD kFunctionLengthMask = 0x7FF;

// An ARM64 entry holds the function length packed (Flag 1 or 2) or in its .xdata record
// (Flag 0), in instructions.
[[nodiscard]] bool Contains(const Module& module, const RUNTIME_FUNCTION& function,
                            DWORD rva) noexcept {
  const DWORD packed = std::get<1>(std::bit_cast<std::array<DWORD, 2>>(function));
  DWORD length = 0;
  if ((packed & kFlagMask) != 0) {
    length = ((packed >> kFunctionLengthShift) & kFunctionLengthMask) * kInstructionSize;
  } else {
    const DWORD header =
        *std::bit_cast<const DWORD*>(module.base + static_cast<std::uintptr_t>(packed));
    length = (header & kXdataFunctionLength) * kInstructionSize;
  }
  return rva - function.BeginAddress < length;
}

[[nodiscard]] PRUNTIME_FUNCTION Resolve(const Module& /*module*/,
                                        RUNTIME_FUNCTION& function) noexcept {
  return &function;
}

// CONTEXT declares Lr (X30) in a union with the X array: read it by offset instead.
[[nodiscard]] DWORD64 LinkRegister(const CONTEXT& context) noexcept {
  std::array<std::byte, sizeof(DWORD64)> bytes{};
  std::ranges::copy(
      std::as_bytes(std::span(&context, 1)).subspan(offsetof(CONTEXT, Lr), bytes.size()),
      bytes.begin());
  return std::bit_cast<DWORD64>(bytes);
}

// Only the innermost frame can be a leaf: its return address is in the link register.
[[nodiscard]] bool UnwindLeaf(CONTEXT& context, bool innermost) noexcept {
  if (!innermost) {
    return false;
  }
  context.Pc = LinkRegister(context);
  return true;
}

#else
#error "QInternals builds for x64 and ARM64 only."
#endif

[[nodiscard]] PRUNTIME_FUNCTION FindFunction(const Module& module, DWORD rva) noexcept {
  const std::span<RUNTIME_FUNCTION> functions(module.functions, module.function_count);
  const auto after = std::ranges::upper_bound(functions, rva, {}, &RUNTIME_FUNCTION::BeginAddress);
  if (after == functions.begin()) {
    return nullptr;
  }
  RUNTIME_FUNCTION& function = *std::prev(after);
  return Contains(module, function, rva) ? Resolve(module, function) : nullptr;
}

// The walk's exception filter: stores the code and handles every exception, so none escapes a
// capture (a shutdown's WARN, steps 4 and 5 and exit code still follow). Allocates nothing and
// takes no lock.
[[nodiscard]] int RecordFault(DWORD code, DWORD* fault) noexcept {
  *fault = code;
  return EXCEPTION_EXECUTE_HANDLER;
}

// Unwinds `context` into `frames`, which hold zeros on entry, and stops at the first zero
// program counter, a frame that does not move, a full buffer or an exception. Returns false
// when an exception ended it, its code in `fault`. Holds no object with a destructor (SEH),
// allocates nothing and takes no lock.
[[nodiscard]] bool Walk(CONTEXT& context, std::span<const Module> modules,
                        std::span<std::uintptr_t> frames, DWORD* fault) noexcept {
  __try {
    bool innermost = true;
    for (std::uintptr_t& frame : frames) {
      const DWORD64 pc = ProgramCounter(context);
      const DWORD64 sp = StackPointer(context);
      if (pc == 0) {
        break;
      }
      frame = static_cast<std::uintptr_t>(pc);
      // A return address follows its call: look up the call itself, which can end a function.
      const std::uintptr_t lookup = innermost ? pc : pc - 1;
      const Module* module = FindModule(modules, lookup);
      const PRUNTIME_FUNCTION function =
          module == nullptr ? nullptr
                            : FindFunction(*module, static_cast<DWORD>(lookup - module->base));
      if (function == nullptr) {
        if (!UnwindLeaf(context, innermost)) {
          break;
        }
      } else {
        PVOID handler_data = nullptr;
        DWORD64 establisher_frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, module->base, pc, function, &context, &handler_data,
                         &establisher_frame, nullptr);
      }
      if (ProgramCounter(context) == pc && StackPointer(context) == sp) {
        break;
      }
      innermost = false;
    }
  } __except (RecordFault(GetExceptionCode(), fault)) {
    return false;  // The frames written so far stand.
  }
  return true;
}

constexpr const wchar_t* kUnavailableUnderEmulation =
    L"stack capture unavailable under emulation; use the ARM64 build";

// The MakeStackCapture probe's result.
struct Probe {
  bool emulated = false;         // An x64 build on an ARM64 host.
  std::optional<Error> failure;  // IsWow64Process2 failed; emulated stays false.
};

// Runs the probe on the first call. An ARM64 build never runs emulated.
[[nodiscard]] const Probe& TheProbe() {
  static const Probe probe = [] {
#if defined(_M_X64)
    const Result<Machine> host = QueryOsMachine();
    if (!host) {
      return Probe{.emulated = false, .failure = host.error()};
    }
    return Probe{.emulated = *host == Machine::kArm64, .failure = std::nullopt};
#else
    return Probe{};
#endif
  }();
  return probe;
}

}  // namespace

struct ModuleMap::State {
  std::vector<Module> modules;  // Sorted by base.
};

Result<ModuleMap> ModuleMap::OfThisProcess() {
  std::vector<HMODULE> handles(kInitialModules);
  for (;;) {
    const auto bytes = static_cast<DWORD>(handles.size() * sizeof(HMODULE));
    DWORD needed = 0;
    if (K32EnumProcessModules(GetCurrentProcess(), handles.data(), bytes, &needed) == 0) {
      return std::unexpected(Error::Win32(GetLastError(), L"K32EnumProcessModules"));
    }
    if (needed <= bytes) {
      handles.resize(needed / sizeof(HMODULE));
      break;
    }
    handles.resize(needed / sizeof(HMODULE) + kModuleSlack);
  }
  auto state = std::make_unique<State>();
  state->modules.reserve(handles.size());
  for (const HMODULE handle : handles) {
    MODULEINFO info{};
    if (K32GetModuleInformation(GetCurrentProcess(), handle, &info, sizeof(info)) == 0) {
      continue;  // Unloaded since the list was read.
    }
    Module module;
    module.base = std::bit_cast<std::uintptr_t>(info.lpBaseOfDll);
    module.end = module.base + info.SizeOfImage;
    module.name = BaseName(handle);
    ReadFunctionTable(module);
    state->modules.push_back(std::move(module));
  }
  std::ranges::sort(state->modules, {}, &Module::base);
  return ModuleMap(std::move(state));
}

ModuleMap::ModuleMap(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
ModuleMap::ModuleMap(ModuleMap&& other) noexcept = default;
ModuleMap& ModuleMap::operator=(ModuleMap&& other) noexcept = default;
ModuleMap::~ModuleMap() = default;

std::wstring ModuleMap::Describe(std::uintptr_t address) const {
  const Module* module = FindModule(state_->modules, address);
  if (module == nullptr) {
    return std::format(L"0x{:X}", address);
  }
  return std::format(L"{}+0x{:X}", module->name, address - module->base);
}

// The CONTEXT has an allocation of its own: its 16-byte alignment would pad State (C4324 on
// ARM64). Both are allocated at construction, so nothing is allocated while the thread is
// suspended.
struct StackWalker::State {
  std::unique_ptr<CONTEXT> context = std::make_unique<CONTEXT>();
  std::array<std::uintptr_t, StackCapture::kMaxFrames> frames{};
  DWORD fault_code = 0;
  bool faulted = false;  // The last walk ended at an exception, fault_code.
};

StackWalker::StackWalker() : state_(std::make_unique<State>()) {}
StackWalker::~StackWalker() = default;

std::optional<std::uint32_t> StackWalker::fault() const noexcept {
  return state_->faulted ? std::optional<std::uint32_t>(state_->fault_code) : std::nullopt;
}

Result<std::span<const std::uintptr_t>> StackWalker::Capture(ThreadHandle thread,
                                                             const ModuleMap& modules) {
  state_->faulted = false;
  state_->fault_code = 0;
  if (GetThreadId(thread) == GetCurrentThreadId()) {
    return std::unexpected(Error::Win32(ERROR_INVALID_PARAMETER, L"StackCapture(this thread)"));
  }
  state_->frames.fill(0);
  *state_->context = CONTEXT{};
  state_->context->ContextFlags = CONTEXT_FULL;
  if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
    return std::unexpected(Error::Win32(GetLastError(), L"SuspendThread"));
  }
  // GetThreadContext completes the suspension, which SuspendThread only requests.
  const bool read = GetThreadContext(thread, state_->context.get()) != 0;
  const DWORD error = read ? ERROR_SUCCESS : GetLastError();
  state_->faulted =
      read && !Walk(*state_->context, modules.state_->modules, state_->frames, &state_->fault_code);
  ResumeThread(thread);
  if (!read) {
    return std::unexpected(Error::Win32(error, L"GetThreadContext"));
  }
  const auto end = std::ranges::find(state_->frames, std::uintptr_t{0});
  return std::span<const std::uintptr_t>(state_->frames.begin(), end);
}

Result<std::span<const std::uintptr_t>> StackWalker::CaptureById(std::uint32_t thread_id,
                                                                 const ModuleMap& modules) {
  const wil::unique_handle opened(
      OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION,
                 FALSE, thread_id));
  if (!opened) {
    return std::unexpected(Error::Win32(GetLastError(), std::format(L"OpenThread({})", thread_id)));
  }
  return Capture(opened.get(), modules);
}

Result<std::span<const std::uintptr_t>> UnavailableStackCapture::Capture(
    ThreadHandle /*thread*/, const ModuleMap& /*modules*/) {
  return std::unexpected(Error::Win32(ERROR_NOT_SUPPORTED, kUnavailableUnderEmulation));
}

Result<std::span<const std::uintptr_t>> UnavailableStackCapture::CaptureById(
    std::uint32_t /*thread_id*/, const ModuleMap& /*modules*/) {
  return std::unexpected(Error::Win32(ERROR_NOT_SUPPORTED, kUnavailableUnderEmulation));
}

std::optional<std::uint32_t> UnavailableStackCapture::fault() const noexcept {
  return std::nullopt;
}

std::unique_ptr<StackCapture> MakeStackCapture() {
  if (TheProbe().emulated) {
    return std::make_unique<UnavailableStackCapture>();
  }
  return std::make_unique<StackWalker>();
}

std::optional<Error> StackCaptureProbeFailure() { return TheProbe().failure; }

}  // namespace qi::native
