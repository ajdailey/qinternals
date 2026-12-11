void Bad(const std::uint8_t* data) {
  // ruleid: reinterpret-cast-in-native
  const auto* bytes = reinterpret_cast<const std::byte*>(data);
  // ruleid: reinterpret-cast-in-native
  auto* info = reinterpret_cast<SYSTEM_PROCESS_INFORMATION*>(buffer.data());
}

void Good(std::span<const std::uint8_t> data) {
  // ok: reinterpret-cast-in-native
  const auto bytes = std::as_bytes(data);
  // ok: reinterpret-cast-in-native
  const auto bits = std::bit_cast<std::uint32_t>(status);
}
