// ruleid: nolint-only-in-resource-ids
int Width() { return 640; }  // NOLINT(cppcoreguidelines-avoid-magic-numbers)

// ruleid: nolint-only-in-resource-ids
// NOLINTNEXTLINE(bugprone-narrowing-conversions)
short Narrow(int value) { return value; }

// ok: nolint-only-in-resource-ids
constexpr int kWidth = 640;

// semgrep --test honors a bare suppression comment on its own line, so these cases name another
// rule; check-planted.ps1 covers the bare form.
// ruleid: nolint-only-in-resource-ids
std::thread worker(Run);  // nosemgrep: threads-through-workers
// ruleid: nolint-only-in-resource-ids
// NOSEMGREP: reinterpret-cast-in-native
const auto* bytes = reinterpret_cast<const std::byte*>(data);
