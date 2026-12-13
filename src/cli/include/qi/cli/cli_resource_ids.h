#pragma once

// String table ids of qi handles' output, which qi.rc defines. rc.exe reads this header and
// understands only preprocessor defines. String ids are unique across every *resource_ids.h
// (cmake/QiResourceIds.cmake).
// NOLINTBEGIN(cppcoreguidelines-macro-to-enum)
// NOLINTBEGIN(modernize-macro-to-enum)
// NOLINTBEGIN(cppcoreguidelines-macro-usage)
#define IDS_HANDLES_LINE 300  // {0} process, {1} PID, {2} type, {3} handle, {4} name.
#define IDS_HANDLES_CSV_HEADER 301
#define IDS_HANDLES_FAILED 302   // {}: the error.
#define IDS_PATTERN_INVALID 303  // {0}: the problem, {1}: its character, from 1.
// The reasons, in names::NameReason order from kPendingIo; {} in IDS_REASON_FAILED: the error.
#define IDS_REASON_PENDING_IO 310
#define IDS_REASON_PROTECTED 311
#define IDS_REASON_ACCESS_DENIED 312
#define IDS_REASON_UNAVAILABLE 313
#define IDS_REASON_EXITED 314
#define IDS_REASON_CLOSED 315
#define IDS_REASON_NOT_DUPLICABLE 316
#define IDS_REASON_FAILED 317
// The pattern refusals, in query::RegexProblem order.
#define IDS_PATTERN_PARENTHESIS 320
#define IDS_PATTERN_BRACKET 321
#define IDS_PATTERN_NOTHING_TO_REPEAT 322
#define IDS_PATTERN_REPEAT 323
#define IDS_PATTERN_ESCAPE 324
#define IDS_PATTERN_RANGE 325
#define IDS_PATTERN_GROUP 326
#define IDS_PATTERN_DEPTH 327
#define IDS_PATTERN_SIZE 328
// NOLINTEND(cppcoreguidelines-macro-usage)
// NOLINTEND(modernize-macro-to-enum)
// NOLINTEND(cppcoreguidelines-macro-to-enum)
