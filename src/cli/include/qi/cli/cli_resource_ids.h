#pragma once

// String table ids of qi handles' and qi modules' output, which qi.rc defines. rc.exe reads this
// header and understands only preprocessor defines. String ids are unique across every
// *resource_ids.h (cmake/QiResourceIds.cmake). NOLINTBEGIN(cppcoreguidelines-macro-to-enum)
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
// qi modules.
#define IDS_MODULES_LINE 340  // {0} process, {1} PID, {2} base, {3} size, {4} kind, {5} path.
#define IDS_MODULES_CSV_HEADER 341
#define IDS_MODULES_FAILED 342            // {}: the error.
#define IDS_MODULES_PROCESS_FAILED 343    // {0} process, {1} PID, {2} the error.
#define IDS_MODULES_DRIVERS_WITHHELD 344  // {0} process, {1} PID.
// The kinds: image, mapped view, image-resource mapping.
#define IDS_KIND_IMAGE 345
#define IDS_KIND_MAPPED 346
#define IDS_KIND_RESOURCE 347
// In snapshot::ModuleArchitecture order from kX86.
#define IDS_ARCH_X86 350
#define IDS_ARCH_X64 351
#define IDS_ARCH_ARM64 352
#define IDS_ARCH_OTHER 353
// In snapshot::Relocation order from kNone.
#define IDS_RELOCATION_NONE 355
#define IDS_RELOCATION_ASLR 356
#define IDS_RELOCATION_FORCED 357
// In snapshot::LoaderMembership order from kNative.
#define IDS_LISTS_NATIVE 360
#define IDS_LISTS_WOW64 361
#define IDS_LISTS_BOTH 362
// In snapshot::LoaderReason order from kProtected; {} in IDS_LOADER_FAILED: the error.
#define IDS_LOADER_PROTECTED 365
#define IDS_LOADER_ACCESS_DENIED 366
#define IDS_LOADER_UNAVAILABLE 367
#define IDS_LOADER_INCOMPLETE 368
#define IDS_LOADER_FAILED 369
// In native::LoadReason order.
#define IDS_LOAD_STATIC_DEPENDENCY 370
#define IDS_LOAD_STATIC_FORWARDER 371
#define IDS_LOAD_DYNAMIC_FORWARDER 372
#define IDS_LOAD_DELAYLOAD 373
#define IDS_LOAD_DYNAMIC 374
#define IDS_LOAD_AS_IMAGE 375
#define IDS_LOAD_AS_DATA 376
#define IDS_LOAD_ENCLAVE_PRIMARY 377
#define IDS_LOAD_ENCLAVE_DEPENDENCY 378
#define IDS_LOAD_PATCH_IMAGE 379
#define IDS_LOAD_UNKNOWN 380
// qi modules -s: {0} the row, {1} the verdict, {2} signer, {3} company, {4} description, {5} file
// version.
#define IDS_FACTS_LINE 385
#define IDS_FACTS_CSV_HEADER 386  // The columns after those of IDS_MODULES_CSV_HEADER.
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
// In enrich::TrustProblem order; {}: Windows' code.
#define IDS_PROBLEM_CONTENT_CHANGED 400
#define IDS_PROBLEM_UNTRUSTED_ROOT 401
#define IDS_PROBLEM_INCOMPLETE_CHAIN 402
#define IDS_PROBLEM_EXPIRED 403
#define IDS_PROBLEM_DISTRUSTED 404
#define IDS_PROBLEM_OTHER 405
// NOLINTEND(cppcoreguidelines-macro-usage)
// NOLINTEND(modernize-macro-to-enum)
// NOLINTEND(cppcoreguidelines-macro-to-enum)
