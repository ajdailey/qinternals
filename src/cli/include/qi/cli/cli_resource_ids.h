#pragma once

// String table ids of the output of qi handles, qi modules and qi network, which qi.rc defines.
// rc.exe reads this header and understands only preprocessor defines. String ids are unique across
// every *resource_ids.h (cmake/QiResourceIds.cmake). NOLINTBEGIN(cppcoreguidelines-macro-to-enum)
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
// qi modules: what it leaves out of System's mapped files.
#define IDS_VIEWS_FAILED 479  // {}: the error.
#define IDS_VIEWS_INCOMPLETE 480
#define IDS_VIEWS_NONE_NAMED 481
#define IDS_VIEWS_UNNAMED 482  // {}: files.
// qi network.
// {0} process, {1} PID, {2} protocol, {3} local, {4} remote, {5} state, {6} service.
#define IDS_NETWORK_LINE 420
#define IDS_NETWORK_CSV_HEADER 421
#define IDS_NETWORK_FAILED 422        // {}: the error.
#define IDS_NETWORK_TABLE_FAILED 423  // {0} the table, {1} the error.
#define IDS_NETWORK_NO_PROCESS 424    // PID 0.
#define IDS_NETWORK_EXITED 425        // A socket whose process has exited.
#define IDS_NETWORK_ANY 426           // A UDP row's remote end.
// In snapshot::EndpointFamily order: the protocol column, and the table in
// IDS_NETWORK_TABLE_FAILED.
#define IDS_PROTOCOL_TCP 430
#define IDS_PROTOCOL_TCP6 431
#define IDS_PROTOCOL_UDP 432
#define IDS_PROTOCOL_UDP6 433
// In snapshot::TcpState order from kClosed.
#define IDS_TCP_CLOSED 440
#define IDS_TCP_LISTEN 441
#define IDS_TCP_SYN_SENT 442
#define IDS_TCP_SYN_RECEIVED 443
#define IDS_TCP_ESTABLISHED 444
#define IDS_TCP_FIN_WAIT1 445
#define IDS_TCP_FIN_WAIT2 446
#define IDS_TCP_CLOSE_WAIT 447
#define IDS_TCP_CLOSING 448
#define IDS_TCP_LAST_ACK 449
#define IDS_TCP_TIME_WAIT 450
#define IDS_TCP_DELETE_TCB 451
// qi capture, on stderr.
#define IDS_CAPTURE_RECORDING 460
#define IDS_CAPTURE_RECORDING_FOR 461  // {}: --seconds.
#define IDS_CAPTURE_COSTLY 462         // {}: why --costly has no effect.
#define IDS_CAPTURE_PROGRESS 463       // {0} seconds, {1} IDS_CAPTURE_EVENTS, {2} lost.
#define IDS_CAPTURE_COUNTS 464         // {0} seconds, {1} IDS_CAPTURE_EVENTS.
#define IDS_CAPTURE_DISCARDED 465      // {}: events.
#define IDS_CAPTURE_LOSSES 466         // {}: IDS_CAPTURE_LOST_*, separated by commas.
#define IDS_CAPTURE_ENDED 467          // {}: the reason.
#define IDS_CAPTURE_INCOMPLETE 468     // {}: the reason.
#define IDS_CAPTURE_WRITING 469        // {}: the file.
#define IDS_CAPTURE_WRITTEN 470        // {0} rows, {1} the file.
#define IDS_CAPTURE_EXPORT_FAILED 471  // {0} the file, {1} the error.
#define IDS_CAPTURE_NOT_WRITTEN 472    // {}: the file.
#define IDS_CAPTURE_CANCEL_HINT 473
#define IDS_CAPTURE_CANCELED 474
#define IDS_CAPTURE_FAILED 475       // {}: the error.
#define IDS_CAPTURE_STOP_FAILED 476  // {}: the error.
#define IDS_CAPTURE_ADMINISTRATOR 477
#define IDS_CAPTURE_FOLDER 478             // {}: the -o value.
#define IDS_CAPTURE_READ_ONLY 490          // {}: the Windows error code.
#define IDS_CAPTURE_IN_USE 491             // {}: the Windows error code.
#define IDS_CAPTURE_EVENTS 492             // {}: events.
#define IDS_CAPTURE_LOST_DROPPED 493       // {}: events.
#define IDS_CAPTURE_LOST_UNREADABLE 494    // {}: events.
#define IDS_CAPTURE_LOST_EVENTS 495        // {}: events.
#define IDS_CAPTURE_LOST_BUFFERS 496       // Buffers lost, with no count of their events.
#define IDS_CAPTURE_RECORDING_FOR_ONE 497  // The singular forms.
#define IDS_CAPTURE_EVENT 498
#define IDS_CAPTURE_DISCARDED_ONE 499
#define IDS_CAPTURE_WRITTEN_ONE 500    // {}: the file.
#define IDS_CAPTURE_NO_FOLDER 501      // {}: the Windows error code.
#define IDS_CAPTURE_ACCESS_DENIED 502  // {}: the Windows error code.
#define IDS_CAPTURE_DISK_FULL 503      // {}: the Windows error code.
#define IDS_CAPTURE_FILE_REFUSED 504   // {0} the -o value, {1} one of the five problems.
#define IDS_CAPTURE_KEPT 505           // {0} the -o value, {1} the file written instead.
#define IDS_CAPTURE_HELD 506           // {0} the -o value, {1} the finished file's temporary path.
#define IDS_CAPTURE_READING 507        // {}: the --load value.
#define IDS_CAPTURE_LOAD_FAILED 508    // {0} the --load value, {1} the error or one of the next.
#define IDS_CAPTURE_LOAD_CANCELED 509  // {}: the --load value.
#define IDS_CAPTURE_LOAD_FORMAT 510    // {}: the Windows error code, as in those below.
#define IDS_CAPTURE_LOAD_VERSION 511
#define IDS_CAPTURE_LOAD_DAMAGED 512
#define IDS_CAPTURE_LOAD_TOO_LARGE 513
#define IDS_CAPTURE_LOAD_MEMORY 514
#define IDS_CAPTURE_LOAD_NO_FILE 515
#define IDS_CAPTURE_LOAD_IN_USE 516
#define IDS_CAPTURE_LOAD_ACCESS_DENIED 517
#define IDS_CAPTURE_LOAD_ELEVATED 518
#define IDS_CAPTURE_NO_SPACE 519  // {}: the error.
// NOLINTEND(cppcoreguidelines-macro-usage)
// NOLINTEND(modernize-macro-to-enum)
// NOLINTEND(cppcoreguidelines-macro-to-enum)
