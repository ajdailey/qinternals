#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "qi/snapshot/column_choice.h"

namespace qi::snapshot {

// The columns the Network tab offers, in the order its Columns dialog lists them; the first nine
// show by default.
enum class NetworkColumn : std::uint8_t {
  kProcess,
  kPid,
  kService,
  kProtocol,
  kLocal,
  kRemote,
  kState,
  kSent,
  kReceived,
  kCreated,
  kSendRate,
  kReceiveRate,
  kPacketsSent,
  kPacketsReceived,
};
inline constexpr std::size_t kNetworkColumnCount = 14;
inline constexpr std::size_t kDefaultNetworkColumnCount = 9;

using ShownNetworkColumn = ShownColumnOf<NetworkColumn>;

// The columns the Network tab shows, left to right, with their widths. An immutable value: each
// change gives another one. The Process column is always shown.
class NetworkLayout {
 public:
  using ColumnId = NetworkColumn;
  static constexpr NetworkColumn kFixed = NetworkColumn::kProcess;  // Always shown.

  // The default columns at their default widths.
  NetworkLayout();
  // `columns` without its repeats, each width held between the narrowest and the widest; the
  // Process column goes first when it is missing.
  explicit NetworkLayout(std::span<const ShownNetworkColumn> columns);

  [[nodiscard]] const std::vector<ShownNetworkColumn>& columns() const noexcept { return columns_; }
  [[nodiscard]] bool Shows(NetworkColumn column) const;
  // Shows exactly `chosen` and the Process column: those shown stay where they are at their
  // widths, the others join at the end at their default widths.
  [[nodiscard]] NetworkLayout WithShown(std::span<const NetworkColumn> chosen) const;

  friend bool operator==(const NetworkLayout&, const NetworkLayout&) = default;

 private:
  std::vector<ShownNetworkColumn> columns_;
};

}  // namespace qi::snapshot
