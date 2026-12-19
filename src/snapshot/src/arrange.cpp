#include "qi/snapshot/arrange.h"

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <variant>
#include <vector>

#include "qi/native/text.h"
#include "qi/snapshot/heatmap.h"
#include "qi/snapshot/highlight.h"

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

[[nodiscard]] bool IsPseudo(const ProcessRow& row) noexcept {
  return row.kind == RowKind::kIdle || row.kind == RowKind::kInterrupts;
}

[[nodiscard]] bool Matches(const ProcessRow& row, const ArrangeRequest& request) {
  const std::wstring_view filter = request.filter;
  if (filter.empty() || native::ContainsIgnoringCase(ShownName(row, request.names), filter) ||
      (row.image_path && *row.image_path &&
       native::ContainsIgnoringCase(**row.image_path, filter))) {
    return true;
  }
  const std::wstring* user = ShownUser(row);
  return (user != nullptr && native::ContainsIgnoringCase(*user, filter)) ||
         (row.kind != RowKind::kInterrupts && std::to_wstring(row.key.pid).contains(filter));
}

// One process to arrange: its row, where that is in its snapshot, and how it stands to the other.
struct Source {
  const ProcessRow* row = nullptr;
  std::uint32_t index = 0;
  bool is_new = false;
  bool exiting = false;
  std::optional<ProcessKey> parent;
};

[[nodiscard]] const ProcessKey& KeyOf(const Source& source) noexcept { return source.row->key; }

// The request's processes and those exiting, by key.
[[nodiscard]] std::vector<Source> Sources(const ArrangeRequest& request) {
  const std::vector<ProcessRow>& rows = request.processes->rows;
  std::vector<Source> sources;
  sources.reserve(rows.size());
  const ProcessSnapshot* previous = request.previous.get();
  for (std::uint32_t i = 0; i < rows.size(); ++i) {
    const ProcessRow& row = rows.at(i);
    const ProcessRow* before = previous != nullptr ? previous->Find(row.key) : nullptr;
    Source source{.row = &row,
                  .index = i,
                  .is_new = previous != nullptr && before == nullptr && !IsPseudo(row),
                  .exiting = false,
                  .parent = row.parent};
    // Its creator exited: the link holds while that row still shows.
    if (!source.parent && before != nullptr) {
      source.parent = before->parent;
    }
    sources.push_back(source);
  }
  if (previous != nullptr && request.highlights.on(HighlightCategory::kExiting)) {
    for (std::uint32_t i = 0; i < previous->rows.size(); ++i) {
      const ProcessRow& row = previous->rows.at(i);
      if (!IsPseudo(row) && request.processes->Find(row.key) == nullptr) {
        sources.push_back(
            {.row = &row, .index = i, .is_new = false, .exiting = true, .parent = row.parent});
      }
    }
    std::ranges::sort(sources, {}, &KeyOf);
  }
  return sources;
}

// Each row's shown parent as an index, kNone for a root, after three steps: the link by key, the
// cycles cut, and the links past rows left out.
class Parents {
 public:
  Parents(const std::vector<Source>& rows, const std::vector<bool>& shown) : parent_(rows.size()) {
    for (std::size_t i = 0; i < rows.size(); ++i) {
      parent_.at(i) = IndexOf(rows, rows.at(i).parent);
    }
    CutCycles();
    for (std::uint32_t& parent : parent_) {
      while (parent != kNone && !shown.at(parent)) {
        parent = parent_.at(parent);
      }
    }
  }

  [[nodiscard]] std::uint32_t Of(std::uint32_t row) const { return parent_.at(row); }

 private:
  [[nodiscard]] static std::uint32_t IndexOf(const std::vector<Source>& rows,
                                             const std::optional<ProcessKey>& key) {
    if (!key) {
      return kNone;
    }
    const auto found = std::ranges::lower_bound(rows, *key, {}, &KeyOf);
    return found != rows.end() && KeyOf(*found) == *key
               ? static_cast<std::uint32_t>(found - rows.begin())
               : kNone;
  }

  // Follows each row's links once: a walk that meets its own path has found a cycle, whose members
  // become roots.
  void CutCycles() {
    enum class Mark : std::uint8_t { kNew, kOnPath, kDone };
    std::vector<Mark> marks(parent_.size(), Mark::kNew);
    std::vector<std::uint32_t> path;
    for (std::uint32_t start = 0; start < parent_.size(); ++start) {
      path.clear();
      std::uint32_t at = start;
      while (at != kNone && marks.at(at) == Mark::kNew) {
        marks.at(at) = Mark::kOnPath;
        path.push_back(at);
        at = parent_.at(at);
      }
      if (at != kNone && marks.at(at) == Mark::kOnPath) {
        for (auto member = std::ranges::find(path, at); member != path.end(); ++member) {
          parent_.at(*member) = kNone;
        }
      }
      for (const std::uint32_t row : path) {
        marks.at(row) = Mark::kDone;
      }
    }
  }

  std::vector<std::uint32_t> parent_;
};

// Where `row` sorts among its siblings before the create time: the pseudo rows and System first, a
// process whose create time is unknown last.
[[nodiscard]] int SiblingRank(const ProcessRow& row) noexcept {
  constexpr int kKnown = 3;
  constexpr int kUnknown = 4;
  switch (row.kind) {
    case RowKind::kIdle:
      return 0;
    case RowKind::kSystem:
      return 1;
    case RowKind::kInterrupts:
      return 2;
    case RowKind::kProcess:
      break;
  }
  return row.key.create_time != 0 ? kKnown : kUnknown;
}

// Each row's children, siblings in order; the last slot holds the roots.
[[nodiscard]] std::vector<std::vector<std::uint32_t>> Children(const std::vector<Source>& rows,
                                                               const std::vector<bool>& shown,
                                                               const Parents& parents) {
  std::vector<std::vector<std::uint32_t>> children(rows.size() + 1);
  for (std::uint32_t i = 0; i < rows.size(); ++i) {
    if (shown.at(i)) {
      const std::uint32_t parent = parents.Of(i);
      children.at(parent == kNone ? rows.size() : parent).push_back(i);
    }
  }
  for (std::vector<std::uint32_t>& siblings : children) {
    std::ranges::sort(siblings, [&rows](std::uint32_t a, std::uint32_t b) {
      const ProcessRow& left = *rows.at(a).row;
      const ProcessRow& right = *rows.at(b).row;
      return std::tuple(SiblingRank(left), left.key.create_time, left.key.pid) <
             std::tuple(SiblingRank(right), right.key.create_time, right.key.pid);
    });
  }
  return children;
}

// The rows of the tree that `keep` holds, depth first, their index in the sources.
[[nodiscard]] std::vector<ArrangedRow> Tree(const std::vector<std::vector<std::uint32_t>>& children,
                                            const std::vector<bool>& keep,
                                            const std::vector<bool>& matches) {
  std::vector<ArrangedRow> arranged;
  std::vector<ArrangedRow> open;  // Rows still to place, the next one last.
  const auto push = [&](const std::vector<std::uint32_t>& siblings, std::uint32_t depth) {
    for (const std::uint32_t row : siblings | std::views::reverse) {
      if (keep.at(row)) {
        ArrangedRow placed;
        placed.index = row;
        placed.depth = depth;
        placed.dimmed = !matches.at(row);
        open.push_back(placed);
      }
    }
  };
  push(children.back(), 0);
  while (!open.empty()) {
    const ArrangedRow row = open.back();
    open.pop_back();
    arranged.push_back(row);
    push(children.at(row.index), row.depth + 1);
  }
  return arranged;
}

// A row's value in the sort column; monostate for none.
using SortValue =
    std::variant<std::monostate, std::uint64_t, std::int64_t, double, std::wstring_view>;

template <typename T>
[[nodiscard]] SortValue ValueOf(const std::optional<T>& value) {
  if constexpr (std::is_same_v<T, double>) {
    return value ? SortValue(*value) : SortValue();
  } else if constexpr (std::is_signed_v<T>) {
    return value ? SortValue(std::int64_t{*value}) : SortValue();
  } else {
    return value ? SortValue(std::uint64_t{*value}) : SortValue();
  }
}

// A text that is empty sorts as no value: last.
[[nodiscard]] SortValue TextValue(const std::optional<Result<std::wstring>>& text) {
  return text && *text && !(*text)->empty() ? SortValue(std::wstring_view(**text)) : SortValue();
}

[[nodiscard]] SortValue IoValue(const ProcessRow& row, std::uint64_t native::IoCounters::* count) {
  return row.io ? SortValue((*row.io).*count) : SortValue();
}

// A row of the pseudo rows has no process behind these.
[[nodiscard]] SortValue ProcessValue(const ProcessRow& row, std::uint64_t value) {
  return IsPseudo(row) ? SortValue() : SortValue(value);
}

[[nodiscard]] SortValue VersionValue(const enrich::FileFacts* file,
                                     std::wstring enrich::VersionFacts::* text) {
  if (file == nullptr || !file->version || !*file->version) {
    return {};
  }
  const std::wstring& value = (**file->version).*text;
  return value.empty() ? SortValue() : SortValue(std::wstring_view(value));
}

// A number sorts before a text.
[[nodiscard]] SortValue SignerValue(const enrich::FileFacts* file) {
  if (file == nullptr || !file->signature) {
    return {};
  }
  const enrich::Signature& signature = *file->signature;
  return enrich::SignerKnown(signature) ? SortValue(std::wstring_view(signature.signer))
                                        : SortValue(static_cast<std::uint64_t>(signature.verdict));
}

[[nodiscard]] SortValue ValueOf(const ProcessRow& row, ProcessColumn column,
                                const PseudoRowNames& names, const enrich::FileFacts* file) {
  switch (column) {
    case ProcessColumn::kName:
      return std::wstring_view(ShownName(row, names));
    case ProcessColumn::kPid:
      // Interrupts shows no PID: its key's is synthetic.
      return row.kind == RowKind::kInterrupts ? SortValue() : std::uint64_t{row.key.pid};
    case ProcessColumn::kCpu:
      return ValueOf(row.cpu_percent);
    case ProcessColumn::kPrivateBytes:
      return ValueOf(row.private_bytes);
    case ProcessColumn::kWorkingSet:
      return ValueOf(row.working_set);
    case ProcessColumn::kIo:
      return ValueOf(row.io_bytes_per_second);
    case ProcessColumn::kUser: {
      const std::wstring* user = ShownUser(row);
      return user != nullptr ? SortValue(std::wstring_view(*user)) : SortValue();
    }
    case ProcessColumn::kGdiObjects:
      return row.gui_objects && *row.gui_objects ? SortValue(std::uint64_t{(**row.gui_objects).gdi})
                                                 : SortValue();
    case ProcessColumn::kUserObjects:
      return row.gui_objects && *row.gui_objects
                 ? SortValue(std::uint64_t{(**row.gui_objects).user})
                 : SortValue();
    case ProcessColumn::kDescription:
      return VersionValue(file, &enrich::VersionFacts::description);
    case ProcessColumn::kCompany:
      return VersionValue(file, &enrich::VersionFacts::company);
    case ProcessColumn::kVersion:
      return VersionValue(file, &enrich::VersionFacts::file_version);
    case ProcessColumn::kSigner:
      return SignerValue(file);
    case ProcessColumn::kImagePath:
      return TextValue(row.image_path);
    case ProcessColumn::kStartTime:
      return row.key.create_time != 0 ? SortValue(row.key.create_time) : SortValue();
    case ProcessColumn::kParentPid:
      return row.kind == RowKind::kProcess ? SortValue(std::uint64_t{row.parent_pid}) : SortValue();
    case ProcessColumn::kThreads:
      return ProcessValue(row, row.thread_count);
    case ProcessColumn::kHandles:
      return ValueOf(row.handle_count);
    case ProcessColumn::kSession:
      return ValueOf(row.session_id);
    case ProcessColumn::kBasePriority:
      return ValueOf(row.base_priority);
    case ProcessColumn::kKernelTime:
      return ValueOf(row.kernel_time);
    case ProcessColumn::kUserTime:
      return ValueOf(row.user_time);
    case ProcessColumn::kPageFaults:
      return ValueOf(row.page_faults);
    case ProcessColumn::kPeakWorkingSet:
      return ValueOf(row.peak_working_set);
    case ProcessColumn::kPrivateWorkingSet:
      return ValueOf(row.private_working_set);
    case ProcessColumn::kVirtualSize:
      return ValueOf(row.virtual_size);
    case ProcessColumn::kReadOperations:
      return IoValue(row, &native::IoCounters::read_operations);
    case ProcessColumn::kWriteOperations:
      return IoValue(row, &native::IoCounters::write_operations);
    case ProcessColumn::kOtherOperations:
      return IoValue(row, &native::IoCounters::other_operations);
    case ProcessColumn::kReadBytes:
      return IoValue(row, &native::IoCounters::read_bytes);
    case ProcessColumn::kWriteBytes:
      return IoValue(row, &native::IoCounters::write_bytes);
    case ProcessColumn::kOtherBytes:
      return IoValue(row, &native::IoCounters::other_bytes);
    case ProcessColumn::kJob:
      return row.in_job && *row.in_job ? SortValue(std::uint64_t{**row.in_job ? 1U : 0U})
                                       : SortValue();
    case ProcessColumn::kPackage:
      return TextValue(row.package);
    case ProcessColumn::kProtection:
      return row.protection && *row.protection && **row.protection != native::ProtectionLevel::kNone
                 ? SortValue(static_cast<std::uint64_t>(**row.protection))
                 : SortValue();
    case ProcessColumn::kServices:
      // By the first name: the cell lists them in order.
      return row.services && *row.services && !(*row.services)->empty()
                 ? SortValue(std::wstring_view((*row.services)->front()))
                 : SortValue();
    case ProcessColumn::kSuspended:
      return row.suspended ? SortValue(std::uint64_t{*row.suspended ? 1U : 0U}) : SortValue();
  }
  return {};
}

// Two values of one column, both known.
[[nodiscard]] std::weak_ordering Compare(const SortValue& a, const SortValue& b) {
  const auto* text = std::get_if<std::wstring_view>(&a);
  const auto* other = std::get_if<std::wstring_view>(&b);
  if (text != nullptr && other != nullptr) {
    return native::CompareIgnoringCase(*text, *other);
  }
  return a < b ? std::weak_ordering::less
               : (b < a ? std::weak_ordering::greater : std::weak_ordering::equivalent);
}

[[nodiscard]] std::vector<ArrangedRow> Flat(const ArrangeRequest& request,
                                            const std::vector<Source>& rows,
                                            const std::vector<bool>& matches) {
  struct Entry {
    std::uint32_t index = 0;
    SortValue value;
  };
  std::vector<Entry> entries;
  for (std::uint32_t i = 0; i < rows.size(); ++i) {
    if (matches.at(i)) {
      const ProcessRow& row = *rows.at(i).row;
      entries.push_back(
          {.index = i,
           .value = ValueOf(row, request.order.column, request.names,
                            FindFacts(request.sort_files.get(), {.process = row.key}))});
    }
  }
  const bool descending = request.order.direction == SortDirection::kDescending;
  // The rows are in key order, which the index keeps among equal values.
  std::ranges::sort(entries, [descending](const Entry& a, const Entry& b) {
    const bool a_known = !std::holds_alternative<std::monostate>(a.value);
    const bool b_known = !std::holds_alternative<std::monostate>(b.value);
    if (a_known != b_known) {
      return a_known;
    }
    const std::weak_ordering order =
        a_known ? Compare(a.value, b.value) : std::weak_ordering::equivalent;
    if (order != 0) {
      return descending ? order > 0 : order < 0;
    }
    return a.index < b.index;
  });
  std::vector<ArrangedRow> arranged;
  arranged.reserve(entries.size());
  for (const Entry& entry : entries) {
    ArrangedRow placed;
    placed.index = entry.index;
    arranged.push_back(placed);
  }
  return arranged;
}

// Turns each placed row's index into its snapshot's, and fills what marks it.
void Mark(std::vector<ArrangedRow>& placed, const std::vector<Source>& sources,
          const ArrangeRequest& request) {
  HeatScale scale{.physical_bytes = request.physical_bytes, .io_bytes_per_second = 0};
  for (const ArrangedRow& row : placed) {
    scale.io_bytes_per_second = std::max(
        scale.io_bytes_per_second, sources.at(row.index).row->io_bytes_per_second.value_or(0));
  }
  for (ArrangedRow& row : placed) {
    const Source& source = sources.at(row.index);
    row.index = source.index;
    row.exiting = source.exiting;
    row.highlight = Classify(*source.row,
                             {.is_new = source.is_new,
                              .exiting = source.exiting,
                              .own_sid = request.own_sid,
                              .dot_net = FindDotNet(request.dot_net.get(), KeyOf(source)),
                              .file = FindFacts(request.files.get(), {.process = KeyOf(source)})},
                             request.highlights);
    if (request.heatmap) {
      row.heat = Heat(*source.row, scale);
    }
  }
}

}  // namespace

const std::wstring& ShownName(const ProcessRow& row, const PseudoRowNames& names) {
  switch (row.kind) {
    case RowKind::kIdle:
      return names.idle;
    case RowKind::kInterrupts:
      return names.interrupts;
    case RowKind::kProcess:
    case RowKind::kSystem:
      break;
  }
  return row.name;
}

const std::wstring* ShownUser(const ProcessRow& row) {
  if (!row.user || !*row.user) {
    return nullptr;
  }
  const UserAccount& account = **row.user;
  return account.name && *account.name ? &**account.name : &account.sid;
}

ArrangedRows Arrange(const ArrangeRequest& request) {
  ArrangedRows arranged{.processes = request.processes,
                        .previous = request.previous,
                        .rows = {},
                        .matches = 0,
                        .filter = request.filter,
                        .dot_net = request.dot_net};
  if (!request.processes) {
    return arranged;
  }
  const std::vector<Source> rows = Sources(request);
  std::vector<bool> shown(rows.size(), true);
  std::vector<bool> matches(rows.size(), false);
  for (std::size_t i = 0; i < rows.size(); ++i) {
    shown.at(i) = request.show_pseudo_rows || !IsPseudo(*rows.at(i).row);
    matches.at(i) = shown.at(i) && Matches(*rows.at(i).row, request);
    arranged.matches += matches.at(i) && !rows.at(i).exiting ? 1U : 0U;
  }
  if (request.order.layout == ProcessLayout::kFlat) {
    arranged.rows = Flat(request, rows, matches);
  } else {
    const Parents parents(rows, shown);
    // The matches and, up each one's links to the first row already kept, their ancestors.
    std::vector<bool> keep(rows.size(), false);
    for (std::uint32_t i = 0; i < rows.size(); ++i) {
      for (std::uint32_t at = matches.at(i) ? i : kNone; at != kNone && !keep.at(at);
           at = parents.Of(at)) {
        keep.at(at) = true;
      }
    }
    arranged.rows = Tree(Children(rows, shown, parents), keep, matches);
  }
  Mark(arranged.rows, rows, request);
  return arranged;
}

}  // namespace qi::snapshot
