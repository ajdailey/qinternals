# libFuzzer targets, one directory each; built by the fuzz presets only (QI_SANITIZE=fuzzer). A
# target's seed corpus is <name>/corpus; a unit test replays it.

# Accepts every input: proves the fuzz build and the gate's time-boxed run.
qi_add_fuzz_target(empty empty/empty_fuzz.cpp)

# The qinternals.conf parser and serializer (SettingsFileTest replays the corpus).
qi_add_fuzz_target(settings settings/settings_fuzz.cpp)
target_link_libraries(qi_fuzz_settings PRIVATE qi::settings)

# The -d and -l parser of both programs (CommandLineTest replays the corpus).
qi_add_fuzz_target(cmdline cmdline/cmdline_fuzz.cpp)
target_link_libraries(qi_fuzz_cmdline PRIVATE qi::log)

# The PE header, export and resource directory parser (PeCorpusTest replays the corpus).
qi_add_fuzz_target(pe_headers pe_headers/pe_headers_fuzz.cpp)
target_link_libraries(qi_fuzz_pe_headers PRIVATE qi::pe)

# The version resource parser (PeCorpusTest replays the corpus).
qi_add_fuzz_target(pe_version pe_version/pe_version_fuzz.cpp)
target_link_libraries(qi_fuzz_pe_version PRIVATE qi::pe)

# The PDB identity reader, the check of a downloaded PDB (PeCorpusTest replays the corpus).
qi_add_fuzz_target(pdb_info pdb_info/pdb_info_fuzz.cpp)
target_link_libraries(qi_fuzz_pdb_info PRIVATE qi::pe)

# The regular expression compiler and matcher (RegexTest replays the corpus).
qi_add_fuzz_target(regex regex/regex_fuzz.cpp)
target_link_libraries(qi_fuzz_regex PRIVATE qi::query)

# The filter box, the stored rules and both evaluated over a row (FilterCorpusTest replays the
# corpus).
qi_add_fuzz_target(filter_expr filter_expr/filter_expr_fuzz.cpp)
target_link_libraries(qi_fuzz_filter_expr PRIVATE qi::query)

# The loader walk over a buffer (FuzzCorpusTest replays the corpus). It reads the native-access
# library's private headers.
qi_add_fuzz_target(loader_walk loader_walk/loader_walk_fuzz.cpp)
target_include_directories(qi_fuzz_loader_walk PRIVATE "${PROJECT_SOURCE_DIR}/src/native/src")
target_link_libraries(qi_fuzz_loader_walk PRIVATE qi::native)

# The RTL_USER_PROCESS_PARAMETERS reader over this process (FuzzCorpusTest replays the corpus).
qi_add_fuzz_target(process_params process_params/process_params_fuzz.cpp)
target_include_directories(qi_fuzz_process_params PRIVATE "${PROJECT_SOURCE_DIR}/src/native/src")
target_link_libraries(qi_fuzz_process_params PRIVATE qi::native)

# The ETW payload walker, the classic fixed layouts and the capture decoders over a layout the
# input describes (FuzzCorpusTest in src/capture replays the corpus and the seeds it generates).
qi_add_fuzz_target(etw_payload etw_payload/etw_payload_fuzz.cpp)
target_link_libraries(qi_fuzz_etw_payload PRIVATE qi::etw qi::capture)

# The capture file reader and the CSV of what it loads, with the file's names (QicFuzzTest in
# src/capture replays the corpus and the seeds it generates). It reads the capture library's private
# headers.
qi_add_fuzz_target(qic_load qic_load/qic_load_fuzz.cpp)
target_include_directories(qi_fuzz_qic_load PRIVATE "${PROJECT_SOURCE_DIR}/src/capture/src")
target_link_libraries(qi_fuzz_qic_load PRIVATE qi::capture qi::paths)

# The Processes and Network tabs' choices in qinternals.conf (ViewSettingsCorpusTest in src/services
# replays the corpus). It reads the services library's private headers.
qi_add_fuzz_target(view_settings view_settings/view_settings_fuzz.cpp)
target_include_directories(qi_fuzz_view_settings PRIVATE "${PROJECT_SOURCE_DIR}/src/services/src")
target_link_libraries(qi_fuzz_view_settings PRIVATE qi::services qi::settings qi::snapshot)

# The two messages between a program and its symbol helper (SymbolMessagesTest replays both corpora).
qi_add_fuzz_target(symbol_request symbol_request/symbol_request_fuzz.cpp)
target_link_libraries(qi_fuzz_symbol_request PRIVATE qi::native)
qi_add_fuzz_target(symbol_reply symbol_reply/symbol_reply_fuzz.cpp)
target_link_libraries(qi_fuzz_symbol_reply PRIVATE qi::native)
