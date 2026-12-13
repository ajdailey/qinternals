// HandleTexts with the words qi.rc gives them, for the cli tests.

#pragma once

#include <string>

#include "qi/cli/handles_output.h"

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

}  // namespace qi::cli::test
