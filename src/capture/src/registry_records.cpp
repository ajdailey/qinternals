#include "registry_records.h"

#include <cstdint>
#include <string_view>

#include "qi/capture/raw_record.h"
#include "qi/etw/classic_events.h"
#include "qi/native/text.h"

namespace qi::capture::detail {

bool ChangesKey(const RawRecord& record) noexcept {
  switch (record.operation) {
    case Operation::kRegCreateKey:
    case Operation::kRegOpenKey:
    case Operation::kRegCloseKey:
    case Operation::kRegKeyName:
      return record.object != 0;
    default:
      return false;
  }
}

std::uint8_t ClassicOpcode(Operation operation) noexcept {
  switch (operation) {
    case Operation::kRegCreateKey:
      return etw::registry_op::kCreate;
    case Operation::kRegOpenKey:
      return etw::registry_op::kOpen;
    case Operation::kRegDeleteKey:
      return etw::registry_op::kDelete;
    case Operation::kRegQueryKey:
      return etw::registry_op::kQuery;
    case Operation::kRegSetValue:
      return etw::registry_op::kSetValue;
    case Operation::kRegDeleteValue:
      return etw::registry_op::kDeleteValue;
    case Operation::kRegQueryValue:
      return etw::registry_op::kQueryValue;
    case Operation::kRegEnumKey:
      return etw::registry_op::kEnumerateKey;
    case Operation::kRegEnumValue:
      return etw::registry_op::kEnumerateValue;
    case Operation::kRegQueryMultipleValue:
      return etw::registry_op::kQueryMultipleValue;
    case Operation::kRegSetInfoKey:
      return etw::registry_op::kSetInformation;
    case Operation::kRegFlushKey:
      return etw::registry_op::kFlush;
    case Operation::kRegCloseKey:
      return etw::registry_op::kClose;
    case Operation::kRegSetSecurity:
      return etw::registry_op::kSetSecurity;
    case Operation::kRegQuerySecurity:
      return etw::registry_op::kQuerySecurity;
    default:
      return 0;
  }
}

bool IsContainerKey(std::wstring_view name) {
  constexpr std::wstring_view kRoot = LR"(\REGISTRY\WC\)";
  return native::EqualsIgnoringCase(name.substr(0, kRoot.size()), kRoot);
}

}  // namespace qi::capture::detail
