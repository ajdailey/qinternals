// A harness that accepts every input. It proves that the fuzz preset builds a libFuzzer target
// and that the gate's time-boxed run works before any parser has a harness.

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* /*data*/, std::size_t /*size*/) {
  return 0;
}
