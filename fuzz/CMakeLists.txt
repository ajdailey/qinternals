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

# The regular expression compiler and matcher (RegexTest replays the corpus).
qi_add_fuzz_target(regex regex/regex_fuzz.cpp)
target_link_libraries(qi_fuzz_regex PRIVATE qi::query)
