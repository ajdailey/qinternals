#include "qi/capture/losses.h"

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "qi/common/log_sink.h"

namespace qi::capture {
namespace {

constexpr std::wstring_view kComponent = L"capture";

[[nodiscard]] std::wstring WithText(std::wstring line, const std::optional<std::wstring>& text) {
  if (text) {
    line += L"; first: ";
    line += *text;
  }
  return line;
}

}  // namespace

LossCounts& LossCounts::operator+=(const LossCounts& other) noexcept {
  dropped += other.dropped;
  gaps += other.gaps;
  decode_failed += other.decode_failed;
  oversized += other.oversized;
  decoder_threw += other.decoder_threw;
  events_lost += other.events_lost;
  buffers_lost += other.buffers_lost;
  return *this;
}

void LossWarnings::Report(const LossCounts& counts, const LossTexts& texts, LogSink& log) {
  const auto warn_once = [&](std::size_t kind, std::uint64_t count, auto line) {
    if (count == 0 || warned_.at(kind)) {
      return;
    }
    warned_.at(kind) = true;
    log.Write(LogLevel::kWarn, kComponent, line());
  };
  warn_once(0, counts.dropped, [&] {
    return std::format(L"records dropped, queue full: {} in {} gaps", counts.dropped, counts.gaps);
  });
  warn_once(1, counts.decode_failed, [&] {
    return WithText(std::format(L"events not decoded: {}", counts.decode_failed),
                    texts.decode_failed);
  });
  warn_once(2, counts.oversized, [&] {
    return std::format(L"records over the per-record limit: {}", counts.oversized);
  });
  warn_once(3, counts.decoder_threw, [&] {
    return WithText(std::format(L"decoder failures on a consumer thread: {}", counts.decoder_threw),
                    texts.decoder_threw);
  });
  warn_once(4, counts.events_lost + counts.buffers_lost, [&] {
    return std::format(L"events lost by the sessions: {} events, {} real-time buffers",
                       counts.events_lost, counts.buffers_lost);
  });
}

}  // namespace qi::capture
