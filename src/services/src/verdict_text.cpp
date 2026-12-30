#include "qi/services/verdict_text.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "qi/common/error.h"
#include "qi/native/string_table.h"
#include "qi/native/values.h"
#include "qi/services/verdict_resource_ids.h"

namespace qi::services {
namespace {

// `pattern` over `arguments`; the pattern itself when it is no format string.
template <typename... Arguments>
[[nodiscard]] std::wstring Filled(const std::wstring& pattern, const Arguments&... arguments) {
  try {
    return std::vformat(pattern, std::make_wformat_args(arguments...));
  } catch (const std::format_error&) {
    return pattern;
  }
}

// The verdict, without a note that the image was not compared.
[[nodiscard]] std::wstring VerdictAlone(const enrich::Signature& signature,
                                        const VerdictWords& words) {
  const std::wstring& text = words.verdicts.at(static_cast<std::size_t>(signature.verdict));
  switch (signature.verdict) {
    case enrich::Verdict::kRevocationUnknown:
      return signature.mode == native::RevocationMode::kCacheOnly ? words.not_checked_online : text;
    case enrich::Verdict::kPartlyCompared:
      return signature.revocation_known ? text : words.partly_no_revocation;
    case enrich::Verdict::kNotTrusted: {
      // The chain's error bits where they are the reason, else Windows' code.
      const std::wstring code = signature.chain_errors != 0
                                    ? std::format(L"chain 0x{:08X}", signature.chain_errors)
                                    : std::format(L"0x{:08X}", signature.code);
      return Filled(
          text, Filled(words.trust_problems.at(static_cast<std::size_t>(signature.problem)), code));
    }
    case enrich::Verdict::kUnreadable:
      return Filled(text, signature.error);
    case enrich::Verdict::kImageDiffers:
      return Filled(text, signature.image);
    default:
      return text;
  }
}

}  // namespace

Result<VerdictWords> LoadVerdictWords() {
  VerdictWords words;
  std::optional<Error> failed;
  // `texts` from consecutive ids starting at `first`.
  const auto load = [&failed](std::uint16_t first, std::span<std::wstring> texts) {
    for (std::wstring& text : texts) {
      Result<std::wstring> loaded = native::LoadResourceString(first++);
      if (loaded) {
        text = *std::move(loaded);
      } else if (!failed) {
        failed = loaded.error();
      }
    }
  };
  load(IDS_FACTS_NO_FILE, {&words.no_file, 1});
  load(IDS_FACTS_NOT_ONLINE, {&words.not_checked_online, 1});
  load(IDS_VERDICT_VERIFIED, words.verdicts);
  load(IDS_PROBLEM_CONTENT_CHANGED, words.trust_problems);
  load(IDS_FACTS_SIGNED, {&words.signed_by, 1});
  load(IDS_FACTS_MAPPED_FILE, {&words.mapped_file, 1});
  load(IDS_FACTS_IMAGE_NOT_COMPARED, {&words.image_not_compared, 1});
  load(IDS_FACTS_PARTLY_NO_REVOCATION, {&words.partly_no_revocation, 1});
  load(IDS_FACTS_PARTLY_REASON, {&words.partly_reason, 1});
  if (failed) {
    return std::unexpected(*failed);
  }
  return words;
}

std::wstring VerdictText(const enrich::Signature& signature, const VerdictWords& words) {
  std::wstring text = VerdictAlone(signature, words);
  if (signature.image.empty() || signature.verdict == enrich::Verdict::kImageDiffers) {
    return text;
  }
  return Filled(signature.verdict == enrich::Verdict::kPartlyCompared ? words.partly_reason
                                                                      : words.image_not_compared,
                text, signature.image);
}

std::wstring SignerText(const enrich::Signature& signature, const VerdictWords& words) {
  std::wstring verdict = VerdictText(signature, words);
  return enrich::SignerKnown(signature) && !signature.signer.empty()
             ? Filled(words.signed_by, signature.signer, verdict)
             : verdict;
}

std::wstring ModulePathText(const FoundModule& module, bool nt_paths, const VerdictWords& words) {
  if (nt_paths && !module.row.nt_path.empty()) {
    return module.row.nt_path;
  }
  return module.mapped_file.empty() ? module.path
                                    : Filled(words.mapped_file, module.path, module.mapped_file);
}

}  // namespace qi::services
