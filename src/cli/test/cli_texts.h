// HandleTexts and ModuleTexts with the words qi.rc gives them, for the cli tests.

#pragma once

#include <string>

#include "qi/cli/handles_output.h"
#include "qi/cli/modules_output.h"
#include "qi/services/verdict_text.h"

namespace qi::cli::test {

[[nodiscard]] inline HandleTexts MockTexts() {
  HandleTexts texts;
  texts.line = L"{0:<24} pid: {1:<6} type: {2:<16} {3:X}: {4}";
  texts.csv_header = L"Process,PID,Handle,Type,Access,Object,Name";
  texts.failed = L"qi: handle search failed: {}";
  texts.invalid_pattern = L"qi: invalid regular expression at character {1}: {0}";
  texts.reasons = {L"",
                   L"(name unavailable: pending synchronous I/O)",
                   L"(name unavailable: protected process)",
                   L"(name unavailable: access denied)",
                   L"(name unavailable on this Windows build)",
                   L"(name unavailable: process exited)",
                   L"(name unavailable: handle closed)",
                   L"(name unavailable: object cannot be duplicated)",
                   L"(name unavailable: {})"};
  texts.problems = {L"unbalanced parenthesis",
                    L"unbalanced bracket",
                    L"nothing to repeat",
                    L"bad repeat",
                    L"bad escape",
                    L"bad range",
                    L"unsupported group",
                    L"groups nested too deep",
                    L"pattern too large"};
  return texts;
}

[[nodiscard]] inline services::VerdictWords MockVerdictWords() {
  services::VerdictWords words;
  words.no_file = L"(no file)";
  words.not_checked_online = L"verified, revocation not checked online";
  words.verdicts = {L"verified",
                    L"verified, revocation unknown: no answer from the servers",
                    L"unsigned",
                    L"damaged signature",
                    L"not trusted: {}",
                    L"revoked",
                    L"(could not be read: {})",
                    L"(changed during the check)",
                    L"(not checked: on a share)"};
  words.trust_problems = {L"the file was changed after it was signed ({})",
                          L"untrusted root certificate ({})",
                          L"issuer certificate missing ({})",
                          L"certificate expired ({})",
                          L"certificate blocked ({})",
                          L"{}"};
  words.signed_by = L"{0} ({1})";
  words.mapped_file = L"{0} (mapped file: {1})";
  return words;
}

[[nodiscard]] inline ModuleTexts MockModuleTexts() {
  ModuleTexts texts;
  texts.line = L"{0:<24} pid: {1:<6} 0x{2:016X} 0x{3:08X} {4:<8} {5}";
  texts.csv_header =
      L"Process,PID,Base,Size,Kind,Architecture,Relocation,Preferred base,Lists,Load count,Load "
      L"reason,Path";
  texts.failed = L"qi: module search failed: {}";
  texts.process_failed = L"qi: {0} ({1}): {2}";
  texts.drivers_withheld = L"qi: {0} ({1}): drivers not listed; run as administrator to list them";
  texts.views_failed = L"views failed: {}";
  texts.views_incomplete = L"views incomplete";
  texts.views_none_named = L"no view named";
  texts.views_unnamed = L"unnamed: {}";
  texts.invalid_pattern = MockTexts().invalid_pattern;
  texts.problems = MockTexts().problems;
  texts.kinds = {L"image", L"mapped", L"resource"};
  texts.architectures = {L"", L"x86", L"x64", L"ARM64", L"other"};
  texts.relocations = {L"", L"none", L"ASLR", L"forced"};
  texts.lists = {L"", L"native", L"WOW64", L"native and WOW64"};
  texts.loader_reasons = {L"",
                          L"",
                          L"(unavailable: protected process)",
                          L"(unavailable: access denied)",
                          L"(unavailable on this Windows build)",
                          L"(unavailable: the loader list could not be read in full)",
                          L"(unavailable: {})"};
  texts.load_reasons = {L"static dependency",
                        L"static forwarder dependency",
                        L"dynamic forwarder dependency",
                        L"delay-load dependency",
                        L"dynamic load",
                        L"as image",
                        L"as data",
                        L"enclave primary",
                        L"enclave dependency",
                        L"patch image",
                        L"unknown"};
  texts.facts_line = L"{0} | {1} | {2} | {3} | {4} | {5}";
  texts.facts_csv_header = L"Signature,Signer,Company,Description,File version,Mapped file";
  texts.verdict = MockVerdictWords();
  return texts;
}

}  // namespace qi::cli::test
