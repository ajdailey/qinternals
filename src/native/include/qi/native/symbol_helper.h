#pragma once

#include <array>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/folders.h"
#include "qi/native/symbol_messages.h"

// Symbol lookups in a child process. The two symbol DLLs parse images and PDBs of any origin, so
// they run in this program's executable started once more with almost no rights, never in the
// program itself.

namespace qi::native {

// The first thing an entry point calls after ApplyLoaderRules, which holds for the helper too. When
// the command line asks for the symbol helper, runs it until the program that started it closes its
// pipe, and returns the exit code; nullopt for every other command line. Started by hand it returns
// kHelperUsageExitCode: it runs only at low integrity with both standard handles on pipes. Opens no
// settings, log or network.
[[nodiscard]] std::optional<int> RunSymbolHelperWhenAsked();

inline constexpr int kHelperUsageExitCode = 2;
inline constexpr int kHelperBadRequestExitCode = 73;
inline constexpr int kHelperNoMemoryExitCode = 74;

// Whether the helper may make the window calls that the load of user32.dll needs.
enum class HelperProgram : std::uint8_t {
  kNoWindows,  // The program does not import user32.dll: refused.
  kWindows,
};

// A file by its volume and its ID there: the same under every name.
struct FileKey {
  std::uint64_t volume_serial = 0;
  std::array<std::uint8_t, kFileIdBytes> file_id{};

  friend auto operator<=>(const FileKey&, const FileKey&) = default;
};

enum class ImageOrigin : std::uint8_t {
  // Below the Windows folder or a Program Files folder, by the open file's final path. The file and
  // its folder, where its PDB is searched, are owned by TrustedInstaller, SYSTEM or the
  // Administrators group, and no other account can write in the folder.
  kSystem,
  kOther,  // Every other image, and one whose folder this user may not read.
};

// An image open for lookups.
class SymbolImage {
 public:
  // Opens `path`, a full path. Refuses with ERROR_NOT_SUPPORTED one that is not on a local drive,
  // and with ERROR_BAD_EXE_FORMAT a file that is no PE image: the helper gets a handle that reads
  // the file with this process's rights. Fails, too, when the image could be of kSystem and its
  // path, owner or folder cannot be read or held; ERROR_SHARING_VIOLATION when a program shares the
  // folder with nobody.
  [[nodiscard]] static Result<SymbolImage> Open(const std::wstring& path);

  SymbolImage(SymbolImage&& other) noexcept;
  SymbolImage& operator=(SymbolImage&& other) noexcept;
  SymbolImage(const SymbolImage&) = delete;
  SymbolImage& operator=(const SymbolImage&) = delete;
  ~SymbolImage();

  // In the folder where its PDB is searched: the final path of a kSystem image, whose folder is
  // held until the destructor, and the path given to Open for every other.
  [[nodiscard]] const std::wstring& path() const noexcept { return path_; }
  [[nodiscard]] const FileKey& key() const noexcept { return key_; }
  [[nodiscard]] ImageOrigin origin() const noexcept {
    return system_folder_ ? ImageOrigin::kSystem : ImageOrigin::kOther;
  }
  [[nodiscard]] void* handle() const noexcept { return file_; }

 private:
  SymbolImage(void* file, std::wstring path, const FileKey& key,
              std::optional<HeldDirectory> system_folder) noexcept;

  void* file_;  // Null after a move.
  std::wstring path_;
  FileKey key_;
  std::optional<HeldDirectory> system_folder_;
};

// Why a helper is of no more use. Only a file it had the request for can be the cause.
enum class HelperEnd : std::uint8_t {
  kEnded,        // It ended without a whole reply: a crash, or Stop.
  kNoMemory,     // It reached its memory limit.
  kTimedOut,     // No whole reply within the bound.
  kBrokenReply,  // A reply out of range, for another request, or with bytes after it.
  kNoRequest,    // The request did not reach it: it had ended or written before, or did not take
                 // it. Also a failed wait of this process.
};

struct HelperFailure {
  HelperEnd end = HelperEnd::kEnded;
  Error error;
};

struct SymbolLookup {
  const SymbolImage* image = nullptr;
  std::uint32_t rva = 0;
  std::wstring_view pdb_folder{};  // Searched after the image's own; its holder keeps it.
};

// One helper process. The destructor ends it.
class SymbolHelper {
 public:
  static constexpr std::size_t kMostMemory = std::size_t{2} << 30U;

  // Returns once the process runs, before it has loaded the DLLs.
  [[nodiscard]] static Result<std::unique_ptr<SymbolHelper>> Start(HelperProgram program);

  SymbolHelper(const SymbolHelper&) = delete;
  SymbolHelper& operator=(const SymbolHelper&) = delete;
  SymbolHelper(SymbolHelper&&) = delete;
  SymbolHelper& operator=(SymbolHelper&&) = delete;
  virtual ~SymbolHelper() = default;

  // One lookup, on a worker: waits for the reply, the helper's end or `bound`, which
  // does not count the computer's sleep. Refuses with
  // ERROR_BAD_PATHNAME, as a reply, a folder whose name holds ';', which separates search paths.
  // After a HelperFailure the process has ended, and every later call fails.
  [[nodiscard]] virtual std::expected<SymbolReply, HelperFailure> Ask(
      const SymbolLookup& lookup, std::chrono::milliseconds bound) = 0;
  // Ends the process, so that an Ask on another thread returns. Any thread.
  virtual void Stop() noexcept = 0;

 protected:
  SymbolHelper() = default;
};

}  // namespace qi::native
