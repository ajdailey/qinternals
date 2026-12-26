void Bad(const std::uint8_t* data) {
  // ruleid: reinterpret-cast-in-native
  const auto* bytes = reinterpret_cast<const std::byte*>(data);
  // ruleid: reinterpret-cast-in-native
  auto* info = reinterpret_cast<SYSTEM_PROCESS_INFORMATION*>(buffer.data());
  // ruleid: reinterpret-cast-in-native
  const Pointer held(reinterpret_cast<int*>(value));
  // ruleid: reinterpret-cast-in-native
  Run([p = reinterpret_cast<int*>(value)] { Use(p); });
  // ruleid: reinterpret-cast-in-native
  return Use(reinterpret_cast<int*>(value));
}

void Good(std::span<const std::uint8_t> data) {
  // ok: reinterpret-cast-in-native
  Log(L"no reinterpret_cast here");
  // ok: reinterpret-cast-in-native
  // A comment may name reinterpret_cast<int*>(p).
  // ok: reinterpret-cast-in-native
  const auto bytes = std::as_bytes(data);
  // ok: reinterpret-cast-in-native
  const auto bits = std::bit_cast<std::uint32_t>(status);
}

// ruleid: reinterpret-cast-in-native
#define QI_MOCK_CAST(value) reinterpret_cast<int*>(value)

// ruleid: reinterpret-cast-in-native
Mock::Mock(void* value) : p_(reinterpret_cast<int*>(value)) {}
