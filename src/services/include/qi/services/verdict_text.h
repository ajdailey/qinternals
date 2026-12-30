#pragma once

#include <array>
#include <string>

#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/services/module_service.h"

namespace qi::services {

// The words for what a check found of a file, the same in qi.exe and qinternals.exe
// (verdict_resource_ids.h); {} is a std::format field.
struct VerdictWords {
  std::wstring no_file;             // A row without a file.
  std::wstring not_checked_online;  // Verdict::kRevocationUnknown of a cache-only check.
  std::array<std::wstring, enrich::kVerdictCount> verdicts;  // kNotTrusted's and kUnreadable's: {}.
  std::array<std::wstring, enrich::kTrustProblemCount> trust_problems;  // {}: its code.
  std::wstring signed_by;             // {0} the signer, {1} the verdict, which comes first.
  std::wstring mapped_file;           // {0} the path the process gives, {1} the file it mapped.
  std::wstring image_not_compared;    // {0} the verdict, {1} why.
  std::wstring partly_no_revocation;  // kPartlyCompared without a revocation status.
  std::wstring partly_reason;         // {0} that verdict, {1} why a mapping was not compared.
};

// Every word from the running executable; fails with the first that cannot be read.
[[nodiscard]] Result<VerdictWords> LoadVerdictWords();

// The verdict alone, as `qi modules -s` prints it. A missing revocation status is always named, and
// so is a process image that was not compared with its file.
[[nodiscard]] std::wstring VerdictText(const enrich::Signature& signature,
                                       const VerdictWords& words);
// The verdict, then the signer's name, for one column: "verified: Mock Signer". A cut cell keeps
// the verdict. Only the verdict where the name proves nothing, which is any but those of
// enrich::SignerKnown.
[[nodiscard]] std::wstring SignerText(const enrich::Signature& signature,
                                      const VerdictWords& words);
// The Path column of a module row: the NT path with `nt_paths` where the row has one, else the
// drive form, with the mapped file after it when that is another one (FoundModule::mapped_file).
[[nodiscard]] std::wstring ModulePathText(const FoundModule& module, bool nt_paths,
                                          const VerdictWords& words);

}  // namespace qi::services
