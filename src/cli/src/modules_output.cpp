#include "qi/cli/modules_output.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "format_text.h"
#include "qi/cli/cli_resource_ids.h"
#include "qi/common/csv.h"
#include "qi/common/visible_text.h"

namespace qi::cli {
namespace {

using detail::FormatText;
using snapshot::LoaderReason;

// Loads `texts` from consecutive ids starting at `first`, from index `from`.
[[nodiscard]] Result<void> LoadRun(std::uint16_t first, std::span<std::wstring> texts,
                                   std::size_t from) {
  std::uint16_t id = first;
  for (std::wstring& text : texts.subspan(from)) {
    if (Result<void> loaded = detail::LoadText(id++, text); !loaded) {
      return loaded;
    }
  }
  return {};
}

template <typename Enum, std::size_t N>
[[nodiscard]] const std::wstring& Word(const std::array<std::wstring, N>& words, Enum value) {
  return words.at(static_cast<std::size_t>(value));
}

// The load count or load reason column: `value` when the loader fields were read, else the
// reason's words.
[[nodiscard]] std::wstring LoaderField(const snapshot::ModuleRow& row, const std::wstring& value,
                                       const ModuleTexts& texts) {
  if (row.loader_reason == LoaderReason::kNone) {
    return value;
  }
  const std::wstring& words = Word(texts.loader_reasons, row.loader_reason);
  return row.loader_reason == LoaderReason::kFailed ? FormatText(words, row.loader_detail) : words;
}

[[nodiscard]] std::wstring LoadReasonText(const snapshot::ModuleRow& row,
                                          const ModuleTexts& texts) {
  if (!row.load_reason) {
    return {};
  }
  return Word(texts.load_reasons, *row.load_reason);
}

[[nodiscard]] std::wstring SignerOf(const services::FoundModule& module) {
  return module.facts && module.facts->signature ? module.facts->signature->signer : std::wstring();
}

// Empty for a file without a version, and one whose version could not be read.
[[nodiscard]] enrich::VersionFacts VersionOf(const services::FoundModule& module) {
  return module.facts && module.facts->version
             ? module.facts->version->value_or(enrich::VersionFacts{})
             : enrich::VersionFacts{};
}

// `text` as a field of a line whose fields a '|' separates: its own ones are marks, as a hidden
// character is, so a path or a signer cannot add a field.
[[nodiscard]] std::wstring BetweenBars(std::wstring text) {
  std::ranges::replace(text, L'|', kHiddenMark);
  return text;
}

}  // namespace

Result<ModuleTexts> LoadModuleTexts() {
  ModuleTexts texts;
  const auto load = &detail::LoadText;
  Result<void> loaded =
      load(IDS_MODULES_LINE, texts.line)
          .and_then([&] { return load(IDS_MODULES_CSV_HEADER, texts.csv_header); })
          .and_then([&] { return load(IDS_MODULES_FAILED, texts.failed); })
          .and_then([&] { return load(IDS_MODULES_PROCESS_FAILED, texts.process_failed); })
          .and_then([&] { return load(IDS_MODULES_DRIVERS_WITHHELD, texts.drivers_withheld); })
          .and_then([&] { return load(IDS_VIEWS_FAILED, texts.views_failed); })
          .and_then([&] { return load(IDS_VIEWS_INCOMPLETE, texts.views_incomplete); })
          .and_then([&] { return load(IDS_VIEWS_NONE_NAMED, texts.views_none_named); })
          .and_then([&] { return load(IDS_VIEWS_UNNAMED, texts.views_unnamed); })
          .and_then([&] { return load(IDS_PATTERN_INVALID, texts.invalid_pattern); })
          .and_then([&] { return LoadRun(IDS_PATTERN_PARENTHESIS, texts.problems, 0); })
          .and_then([&] { return LoadRun(IDS_KIND_IMAGE, texts.kinds, 0); })
          .and_then([&] { return LoadRun(IDS_ARCH_X86, texts.architectures, 1); })
          .and_then([&] { return LoadRun(IDS_RELOCATION_NONE, texts.relocations, 1); })
          .and_then([&] { return LoadRun(IDS_LISTS_NATIVE, texts.lists, 1); })
          .and_then([&] {
            return LoadRun(IDS_LOADER_PROTECTED, texts.loader_reasons,
                           static_cast<std::size_t>(LoaderReason::kProtected));
          })
          .and_then([&] { return LoadRun(IDS_LOAD_STATIC_DEPENDENCY, texts.load_reasons, 0); })
          .and_then([&] { return load(IDS_FACTS_LINE, texts.facts_line); })
          .and_then([&] { return load(IDS_FACTS_CSV_HEADER, texts.facts_csv_header); })
          .and_then([&] {
            return services::LoadVerdictWords().transform(
                [&texts](services::VerdictWords&& words) { texts.verdict = std::move(words); });
          });
  if (!loaded) {
    return std::unexpected(loaded.error());
  }
  return texts;
}

std::wstring ModuleKindText(const snapshot::ModuleRow& row, const ModuleTexts& texts) {
  return row.image_resource ? texts.kinds.back() : Word(texts.kinds, row.kind);
}

std::wstring FormatModuleRow(const services::FoundModule& module, bool nt_paths,
                             const ModuleTexts& texts) {
  return FormatText(texts.line, module.process_name, module.row.process.pid, module.row.base,
                    module.row.size, ModuleKindText(module.row, texts),
                    services::ModulePathText(module, nt_paths, texts.verdict));
}

std::wstring ModuleCsvRow(const services::FoundModule& module, bool nt_paths,
                          const ModuleTexts& texts) {
  const snapshot::ModuleRow& row = module.row;
  const std::wstring preferred =
      row.preferred_base != 0 ? std::format(L"0x{:X}", row.preferred_base) : std::wstring();
  const std::wstring count = row.load_count ? std::format(L"{}", *row.load_count) : std::wstring();
  return std::format(L"{},{},0x{:X},0x{:X},{},{},{},{},{},{},{},{}", CsvField(module.process_name),
                     row.process.pid, row.base, row.size, CsvField(ModuleKindText(row, texts)),
                     CsvField(Word(texts.architectures, row.architecture)),
                     CsvField(Word(texts.relocations, row.relocation)), preferred,
                     CsvField(Word(texts.lists, row.lists)),
                     CsvField(LoaderField(row, count, texts)),
                     CsvField(LoaderField(row, LoadReasonText(row, texts), texts)),
                     CsvField(nt_paths && !row.nt_path.empty() ? row.nt_path : module.path));
}

std::wstring ModuleVerdictText(const services::FoundModule& module, const ModuleTexts& texts) {
  return module.facts ? services::VerdictText(module.facts->signature.value_or(enrich::Signature{}),
                                              texts.verdict)
                      : texts.verdict.no_file;
}

std::wstring WithModuleFacts(std::wstring_view line, const services::FoundModule& module,
                             const ModuleTexts& texts) {
  const enrich::VersionFacts version = VersionOf(module);
  return FormatText(texts.facts_line, BetweenBars(std::wstring(line)),
                    BetweenBars(ModuleVerdictText(module, texts)), BetweenBars(SignerOf(module)),
                    BetweenBars(version.company), BetweenBars(version.description),
                    BetweenBars(version.file_version));
}

std::wstring WithModuleFactsCsv(std::wstring_view line, const services::FoundModule& module,
                                const ModuleTexts& texts) {
  const enrich::VersionFacts version = VersionOf(module);
  return std::format(L"{},{},{},{},{},{},{}", line, CsvField(ModuleVerdictText(module, texts)),
                     CsvField(SignerOf(module)), CsvField(version.company),
                     CsvField(version.description), CsvField(version.file_version),
                     CsvField(module.mapped_file));
}

std::wstring ModuleSearchFailure(std::wstring_view error, const ModuleTexts& texts) {
  return FormatText(texts.failed, error);
}

std::wstring ModuleProcessFailure(const services::ModuleFailure& failure,
                                  const ModuleTexts& texts) {
  if (failure.drivers_withheld) {
    return FormatText(texts.drivers_withheld, failure.process_name, failure.process.pid);
  }
  return FormatText(texts.process_failed, failure.process_name, failure.process.pid, failure.error);
}

std::wstring SystemViewsLine(const services::SystemViewsNote& note, const ModuleTexts& texts) {
  switch (note.read) {
    case snapshot::SystemViewsRead::kFailed:
      return FormatText(texts.views_failed, note.error);
    case snapshot::SystemViewsRead::kIncomplete:
      return texts.views_incomplete;
    case snapshot::SystemViewsRead::kNoneNamed:
      return texts.views_none_named;
    case snapshot::SystemViewsRead::kRead:
      break;
  }
  return note.unnamed == 0 ? std::wstring() : FormatText(texts.views_unnamed, note.unnamed);
}

}  // namespace qi::cli
