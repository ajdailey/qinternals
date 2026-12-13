#pragma once

// String table ids of the usage lines, which qi.rc and qinternals.rc each define in their own
// words. rc.exe reads this header and understands only preprocessor defines.
// NOLINTBEGIN(cppcoreguidelines-macro-to-enum)
// NOLINTBEGIN(modernize-macro-to-enum)
// NOLINTBEGIN(cppcoreguidelines-macro-usage)
#define IDS_USAGE 1
#define IDS_UNKNOWN_ARGUMENT 2  // {}: the argument.
#define IDS_MISSING_LEVEL 3
#define IDS_UNKNOWN_LEVEL 4  // {}: the level given.
#define IDS_MISSING_VALUE 5  // {}: the option.
// NOLINTEND(cppcoreguidelines-macro-usage)
// NOLINTEND(modernize-macro-to-enum)
// NOLINTEND(cppcoreguidelines-macro-to-enum)
