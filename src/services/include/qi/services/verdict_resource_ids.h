#pragma once

// String table ids of the signature verdicts and of what else a row says of its file
// (apps/verdict_strings.rc); qi.rc and qinternals.rc include that fragment. rc.exe reads this
// header and understands only preprocessor defines.
// NOLINTBEGIN(cppcoreguidelines-macro-to-enum)
// NOLINTBEGIN(modernize-macro-to-enum)
// NOLINTBEGIN(cppcoreguidelines-macro-usage)
#define IDS_FACTS_NO_FILE 387
#define IDS_FACTS_NOT_ONLINE 388  // kRevocationUnknown of a cache-only check.
// In enrich::Verdict order; {} in IDS_VERDICT_NOT_TRUSTED: the problem, in IDS_VERDICT_UNREADABLE:
// the error.
#define IDS_VERDICT_VERIFIED 390
#define IDS_VERDICT_REVOCATION_UNKNOWN 391
#define IDS_VERDICT_UNSIGNED 392
#define IDS_VERDICT_DAMAGED 393
#define IDS_VERDICT_NOT_TRUSTED 394
#define IDS_VERDICT_REVOKED 395
#define IDS_VERDICT_UNREADABLE 396
#define IDS_VERDICT_CHANGED 397
#define IDS_VERDICT_NOT_CHECKED 398
#define IDS_VERDICT_IMAGE_DIFFERS 399  // {}: where.
// In enrich::TrustProblem order; {}: Windows' code.
#define IDS_PROBLEM_CONTENT_CHANGED 400
#define IDS_PROBLEM_UNTRUSTED_ROOT 401
#define IDS_PROBLEM_INCOMPLETE_CHAIN 402
#define IDS_PROBLEM_EXPIRED 403
#define IDS_PROBLEM_DISTRUSTED 404
#define IDS_PROBLEM_OTHER 405
#define IDS_FACTS_SIGNED 406              // {0} the signer of a verified file, {1} the verdict.
#define IDS_FACTS_MAPPED_FILE 407         // {0} the path the process gives, {1} the file it mapped.
#define IDS_FACTS_IMAGE_NOT_COMPARED 408  // {0} the verdict, {1} why the image was not compared.
// NOLINTEND(cppcoreguidelines-macro-usage)
// NOLINTEND(modernize-macro-to-enum)
// NOLINTEND(cppcoreguidelines-macro-to-enum)
