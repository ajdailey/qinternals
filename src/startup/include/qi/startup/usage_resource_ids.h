#pragma once

// String table ids of the usage lines, which qi.rc and qinternals.rc each define in their own
// words. rc.exe reads this header and understands only preprocessor defines.
// NOLINTBEGIN(cppcoreguidelines-macro-to-enum)
// NOLINTBEGIN(modernize-macro-to-enum)
// NOLINTBEGIN(cppcoreguidelines-macro-usage)
#define IDS_USAGE 1
#define IDS_UNKNOWN_ARGUMENT 2  // {}: the argument.
#define IDS_MISSING_LEVEL 3
#define IDS_UNKNOWN_LEVEL 4   // {}: the level given.
#define IDS_MISSING_VALUE 5   // {}: the option.
#define IDS_NOT_CSV 6         // {}: the file name given. qi.exe only.
#define IDS_BAD_SECONDS 7     // {}: the value given. qi.exe only.
#define IDS_NOT_OUTPUT 8      // {}: the file name given. qi.exe only.
#define IDS_NOT_QIC 9         // {}: the file name given. qi.exe only.
#define IDS_NOT_WITH_LOAD 10  // {}: the option. qi.exe only.
// NOLINTEND(cppcoreguidelines-macro-usage)
// NOLINTEND(modernize-macro-to-enum)
// NOLINTEND(cppcoreguidelines-macro-to-enum)
