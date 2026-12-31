// Busy coverage: every Workers submission site in src and apps, outside the tests and the Workers
// implementation (src/workers, but for its client DispatchWatchdog), is in the table below,
// marked busy (an operation the user starts: the busy cursor shows) or continuous (ambient and
// lazy work, and the programs' own start-up: the status bar shows it). The test scans the sources:
// a Submit, Every, Dedicated* or Terminable call names its site with the first wide string literal
// in its arguments, prefixed "<app> " under apps/<app>, and states its busy kind with a Busy::kBusy
// or Busy::kContinuous in them (the services Delivery checks the controller's guard against it).
// Each fails: a site missing from the table, a call with no literal name, a table row with no site
// or with more than one, a row whose kind differs from the one its site states, a site stating both
// kinds, and a busy row whose site states none (a site with no stated kind holds no busy guard).

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "qi/services/busy.h"

namespace qi::controllers {
namespace {

using services::Busy;
using Table = std::map<std::string, Busy>;

// The busy coverage table: the task name of every submission site.
const Table& CoverageTable() {
  static const Table kTable{
      {"refresh now", Busy::kBusy},             // ProcessService::RefreshNow, View > Refresh Now.
      {"arrange rows", Busy::kBusy},            // ProcessService::Arrange after a user change.
      {"arrange new pair", Busy::kContinuous},  // ProcessService::Arrange after an ambient pair.
      {"system history", Busy::kContinuous},    // ProcessService::ReadSystemHistory, graphs.
      {"process history", Busy::kContinuous},   // ProcessService::ReadProcessHistory, graphs.
      {"handle search", Busy::kBusy},           // HandleService::Search: Search, Refresh.
      {"handle refresh", Busy::kContinuous},    // Search: Auto-refresh, the lower pane.
      {"handle sort", Busy::kBusy},             // HandleService::Sort: a header click.
      {"handle resort", Busy::kContinuous},     // Sort after an Auto-refresh.
      {"handle discard", Busy::kContinuous},    // HandleService::Discard: a replaced result.
      {"handle auto-refresh", Busy::kContinuous},  // HandleService::RunEvery: the interval.
      {"module snapshot", Busy::kBusy},            // ModuleService::Search: Search, Refresh.
      {"module refresh", Busy::kContinuous},       // Search: Auto-refresh, the lower pane.
      {"module sort", Busy::kBusy},                // ModuleService::Sort: a header click.
      {"module discard", Busy::kContinuous},       // ModuleService::Discard: a replaced result.
      {"module auto-refresh", Busy::kContinuous},  // ModuleService::RunEvery: the interval.
      {"dotnet check", Busy::kContinuous},         // DotNetService::Detect: rows on screen.
      {"names", Busy::kContinuous},                // HandleService's qi-names terminable worker.
      {"qi process-reads", Busy::kContinuous},     // Reads of other processes' memory: their
      {"qinternals process-reads", Busy::kContinuous},  // qi-process-reads terminable worker.
      {"token-sid", Busy::kContinuous},                 // HandleService's token account lookups.
      {"ambient refresh", Busy::kContinuous},           // AmbientRefresh's Every: the ambient tick.
      {"sid", Busy::kContinuous},                       // AmbientRefresh's qi-sid account lookups.
      {"symbol lookup", Busy::kContinuous},             // SymbolEngine::Find: one request.
      {"symbol helper idle", Busy::kContinuous},        // HelperLookups: ends an idle helper.
      {"symbol download", Busy::kContinuous},           // SymbolDownloader::Fetch: one transfer.
      {"symbol test", Busy::kBusy},                     // SymbolService::Test, Options > Symbols.
      {"clear symbol cache", Busy::kBusy},              // SymbolService::ClearCache.
      {"open-symbol-cache", Busy::kBusy},               // SymbolService::OpenCache.
      {"verify-{}", Busy::kContinuous},                 // Enricher's qi-verify-<n> threads.
      {"file facts", Busy::kContinuous},                // Enricher: the answers of one check.
      {"file facts updates", Busy::kContinuous},        // FileFactsService's feeds: rows on screen.
      {"verify signature", Busy::kBusy},                // FileFactsService::Verify: one row's file.
      {"qi log", Busy::kContinuous},                    // The log writer thread.
      {"qi startup", Busy::kContinuous},                // qi --version: Start and the About facts.
      {"qi handles startup", Busy::kContinuous},        // qi handles: Start, probes, the service.
      {"qi modules startup", Busy::kContinuous},        // qi modules: Start, probes, the service.
      {"qinternals log", Busy::kContinuous},
      {"qinternals startup", Busy::kContinuous},  // Start, probes and UI icons, before any window.
      {"icon cache", Busy::kContinuous},     // MainWindow::RequestIcons: the icons for a new DPI.
      {"image icon", Busy::kContinuous},     // ImageIconCache: a program's icon, rows on screen.
      {"recent lines", Busy::kBusy},         // LogService::ReadRecentLines, Show Log.
      {"debug log file", Busy::kBusy},       // LogService::SetDebugLogFile.
      {"open-log-folder", Busy::kBusy},      // LogService::OpenLogFolder.
      {"save diagnostics", Busy::kBusy},     // LogService::SaveDiagnostics.
      {"about", Busy::kBusy},                // AboutService::ReadAbout, Help > About.
      {"open-link", Busy::kBusy},            // AboutService::OpenProjectPage.
      {"open-file-location", Busy::kBusy},   // FileService::OpenFileLocation.
      {"launch", Busy::kContinuous},         // LaunchCalls' qi-launch thread, held by the shell.
      {"app mode", Busy::kContinuous},       // SettingsService::ReadAppMode, System theme.
      {"save settings", Busy::kContinuous},  // The settings saves, one at a time.
      {"retry settings save", Busy::kContinuous},  // SharedSettings: a save that failed.
      {"flush settings", Busy::kBusy},    // SettingsService::Flush, Restart as Administrator.
      {"restart elevated", Busy::kBusy},  // RestartService::Restart.
      {"elevate", Busy::kContinuous},     // Its qi-elevate thread, held by the prompt.
      {"qinternals restart event", Busy::kContinuous},  // A restarted instance reports its window.
      {"watchdog", Busy::kContinuous},     // DispatchWatchdog's qi-watchdog thread, -d debug.
      {"endpoint snapshot", Busy::kBusy},  // NetworkService::Take: Refresh Now, qi network.
      {"endpoint watch start", Busy::kContinuous},       // NetworkService::Watch's first snapshot.
      {"endpoint watch", Busy::kContinuous},             // NetworkService::Watch: the interval.
      {"arrange endpoints", Busy::kBusy},                // NetworkService::Arrange: a user change.
      {"arrange endpoint snapshot", Busy::kContinuous},  // NetworkService::Arrange: a snapshot.
      {"address names", Busy::kContinuous},              // NetworkService::Resolve: rows shown.
      {"dns-{}", Busy::kContinuous},                     // AddressNames' qi-dns-<n> threads.
      {"qi network startup", Busy::kContinuous},         // qi network: Start, probes, the service.
      {"{} start", Busy::kContinuous},       // CountersService::Count: "network counters start" and
                                             // "disk counters start", as the next three.
      {"{} join", Busy::kContinuous},        // Count: a list joining a running session.
      {"{} update", Busy::kContinuous},      // CountersService::Count: the interval.
      {"{} stop", Busy::kContinuous},        // CountersService::Stop: the last one.
      {"etw-{}", Busy::kContinuous},         // etw::Consumer's qi-etw-<kind> thread.
      {"capture-merge", Busy::kContinuous},  // Capture::Start: the merge.
      {"capture-flush", Busy::kContinuous},  // Capture::Start: the sessions' flushes.
      {"capture release", Busy::kContinuous},  // Capture: a replaced store's memory.
      {"capture-names", Busy::kContinuous},    // CaptureService's name queries of the open handles.
      {"capture-reads", Busy::kContinuous},    // CaptureService's qi-capture-reads worker.
      {"capture command lines", Busy::kContinuous},   // Capture's merge: whole command lines.
      {"capture start", Busy::kBusy},                 // CaptureService::Start.
      {"capture updates", Busy::kContinuous},         // Start: the running capture's state.
      {"capture stop", Busy::kBusy},                  // CaptureService::Stop, the user's.
      {"capture end", Busy::kContinuous},             // Stop of a capture that ended by itself.
      {"capture export", Busy::kBusy},                // CaptureService::Export.
      {"capture load", Busy::kBusy},                  // CaptureService::Load.
      {"loaded capture release", Busy::kContinuous},  // CaptureService::Clear of a loaded one.
      {"qi capture startup", Busy::kContinuous},      // qi capture: Start, probes, the service.
  };
  return kTable;
}

struct Site {
  std::string name;
  bool states_busy = false;  // Its arguments name Busy::kBusy.
  bool states_continuous = false;
};

struct Scan {
  std::vector<Site> sites;
  std::vector<std::string> unnamed;  // Calls with no wide string literal before their ';'.
};

// `text` with its line splices joined and its comments removed, in one pass that keeps raw,
// string and character literals and numbers (a digit separator is not a quote), so a comment
// marker inside a literal or a /* inside a line comment hides no code, and a line comment ending
// in a backslash takes the next line, as the compiler reads it.
[[nodiscard]] std::string StripComments(const std::string& text) {
  static const std::regex kSplice(R"(\\\r?\n)");
  // A raw string first: its delimiter (group 1) ends it, and a quote inside it ends nothing.
  static const std::regex kToken(
      R"re(R"([^()\\\s]{0,16})\([\s\S]*?\)\1"|//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'|\b\d[\w']*)re");
  const std::string joined = std::regex_replace(text, kSplice, "");
  std::string code;
  auto copied = joined.begin();
  for (auto token = std::sregex_iterator(joined.begin(), joined.end(), kToken);
       token != std::sregex_iterator(); ++token) {
    const auto start = joined.begin() + token->position();
    code.append(copied, start);
    const std::string matched = token->str();
    if (matched.starts_with("/*")) {
      code.push_back(' ');
    } else if (!matched.starts_with("//")) {
      code.append(matched);
    }
    copied = start + token->length();
  }
  code.append(copied, joined.end());
  return code;
}

// The submission sites in one source text.
[[nodiscard]] Scan ScanText(const std::string& text) {
  const std::string code = StripComments(text);
  static const std::regex kCall(
      R"(\b(Submit|Every|Dedicated|DedicatedUntilRelease|DedicatedAbandonable|Terminable)\s*\()");
  static const std::regex kName(R"re(L"([^"]*)")re");
  static const std::regex kBusy(R"(\bBusy::(kBusy|kContinuous)\b)");
  Scan scan;
  for (auto call = std::sregex_iterator(code.begin(), code.end(), kCall);
       call != std::sregex_iterator(); ++call) {
    const auto start = code.begin() + call->position() + call->length();
    const auto end = std::find(start, code.end(), ';');
    std::smatch name;
    if (!std::regex_search(start, end, name, kName)) {
      scan.unnamed.push_back(call->str() + " at offset " + std::to_string(call->position()));
      continue;
    }
    Site site{.name = name.str(1)};
    for (auto busy = std::sregex_iterator(start, end, kBusy); busy != std::sregex_iterator();
         ++busy) {
      (busy->str(1) == "kBusy" ? site.states_busy : site.states_continuous) = true;
    }
    scan.sites.push_back(std::move(site));
  }
  return scan;
}

// The submission sites in one source file, `relative` to the repository root. Under apps/<app> a
// site is named "<app> <literal>": both programs name their log and start-up tasks alike.
[[nodiscard]] Scan ScanFile(const std::filesystem::path& relative, const std::string& text) {
  Scan scan = ScanText(text);
  for (std::string& unnamed : scan.unnamed) {
    unnamed.insert(0, relative.generic_string() + ": ");
  }
  const std::vector<std::filesystem::path> parts(relative.begin(), relative.end());
  if (parts.size() > 2 && parts.at(0) == "apps") {
    for (Site& site : scan.sites) {
      site.name.insert(0, parts.at(1).string() + " ");
    }
  }
  return scan;
}

// Every product C++ source under src and apps: test directories and src/workers left out, but for
// DispatchWatchdog, which is a Workers client.
[[nodiscard]] Scan ScanSources() {
  const std::set<std::string> extensions{".cpp", ".cc", ".cxx", ".h", ".hpp", ".inl", ".ixx"};
  const std::filesystem::path root(QI_SOURCE_DIR);
  const std::string kWatchdogSource = "src/workers/src/dispatch_watchdog.cpp";
  Scan all;
  for (const char* top : {"src", "apps"}) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root / top)) {
      const std::filesystem::path relative = entry.path().lexically_relative(root);
      if (!entry.is_regular_file() || !extensions.contains(entry.path().extension().string()) ||
          (relative.generic_string().starts_with("src/workers/") &&
           relative.generic_string() != kWatchdogSource) ||
          std::ranges::any_of(relative,
                              [](const std::filesystem::path& part) { return part == "test"; })) {
        continue;
      }
      std::ifstream file(entry.path(), std::ios::binary);
      std::ostringstream text;
      text << file.rdbuf();
      Scan scan = ScanFile(relative, text.str());
      std::ranges::move(scan.unnamed, std::back_inserter(all.unnamed));
      std::ranges::move(scan.sites, std::back_inserter(all.sites));
    }
  }
  return all;
}

[[nodiscard]] std::string KindName(Busy busy) {
  return busy == Busy::kBusy ? "busy" : "continuous";
}

// Each way `sites` and `table` disagree, one line each.
[[nodiscard]] std::vector<std::string> Problems(const std::vector<Site>& sites,
                                                const Table& table) {
  std::vector<std::string> problems;
  for (const Site& site : sites) {
    const auto row = table.find(site.name);
    if (row == table.end()) {
      problems.push_back("'" + site.name + "': not in the table");
    } else if (site.states_busy && site.states_continuous) {
      problems.push_back("'" + site.name + "': states both kinds");
    } else if (site.states_busy != (row->second == Busy::kBusy)) {
      const char* stated = site.states_busy         ? "busy"
                           : site.states_continuous ? "continuous"
                                                    : "none";
      problems.push_back("'" + site.name + "': listed " + KindName(row->second) + ", states " +
                         stated);
    }
  }
  for (const auto& [name, busy] : table) {
    const auto count = std::ranges::count(sites, name, &Site::name);
    if (count != 1) {
      problems.push_back("'" + name + "': " + std::to_string(count) + " sites");
    }
  }
  return problems;
}

TEST(BusyCoverageTest, EverySubmissionSiteIsInTheTable) {
  const Scan scan = ScanSources();
  ASSERT_EQ(std::ranges::count(scan.sites, std::string("watchdog"), &Site::name), 1)
      << "src/workers/src/dispatch_watchdog.cpp is scanned";
  EXPECT_EQ(scan.unnamed, std::vector<std::string>{});
  EXPECT_EQ(Problems(scan.sites, CoverageTable()), std::vector<std::string>{});
}

// Planted sources: a component's unlisted timer, a call with no literal name, and a services
// site whose table row names the other kind; each is reported.
TEST(BusyCoverageTest, PlantedSitesAndAMislabeledRowFail) {
  const Scan component = ScanText(
      "void Planted(workers::Workers& workers) {\n"
      "  // Submit(workers::Pool::kIo, L\"commented out\", Task());\n"
      "  /* Dedicated(L\"block comment\", Task()); */\n"
      "  timer_ = workers.Every(kPeriod, workers::Pool::kIo, L\"planted timer\", Task());\n"
      "  static_cast<void>(workers.Submit(workers::Pool::kIo, std::move(name), Task()));\n"
      "}\n");
  ASSERT_EQ(component.sites.size(), 1U);
  EXPECT_EQ(component.sites.front().name, "planted timer");
  EXPECT_FALSE(component.sites.front().states_busy || component.sites.front().states_continuous);
  EXPECT_EQ(component.unnamed.size(), 1U) << "the Submit call names no literal";
  EXPECT_EQ(Problems(component.sites, {{"planted timer", Busy::kContinuous}}),
            std::vector<std::string>{});
  EXPECT_EQ(Problems(component.sites, {}),
            std::vector<std::string>{"'planted timer': not in the table"});
  EXPECT_EQ(Problems(component.sites, {{"planted timer", Busy::kBusy}}),
            std::vector<std::string>{"'planted timer': listed busy, states none"});

  const Scan service = ScanText(
      "  return TicketOf(workers_->Submit(workers::Pool::kIo, L\"planted refresh\",\n"
      "      DeliveringTask(MakeDelivery(generation, std::move(busy), Busy::kBusy, done),\n"
      "                     Work())));\n"
      "  return TicketOf(workers_->Submit(workers::Pool::kIo, L\"planted both\",\n"
      "      Task(Busy::kBusy, Busy::kContinuous)));\n");
  EXPECT_EQ(Problems(service.sites,
                     {{"planted refresh", Busy::kContinuous}, {"planted both", Busy::kBusy}}),
            (std::vector<std::string>{"'planted refresh': listed continuous, states busy",
                                      "'planted both': states both kinds"}));
  EXPECT_EQ(Problems({}, {{"planted refresh", Busy::kBusy}}),
            std::vector<std::string>{"'planted refresh': 0 sites"});
}

// A site in an apps source takes its program's name: the planted one is unlisted, and the
// existing "startup" row of one program does not cover the other's.
TEST(BusyCoverageTest, APlantedAppsSiteIsNamedByItsProgram) {
  const Scan app = ScanFile(
      std::filesystem::path("apps") / "qi" / "planted.cpp",
      "  static_cast<void>(workers.Submit(qi::workers::Pool::kIo, L\"planted\", Task()));\n"
      "  static_cast<void>(workers.Submit(qi::workers::Pool::kIo, L\"startup\", Task()));\n");
  ASSERT_EQ(app.sites.size(), 2U);
  EXPECT_EQ(Problems(app.sites, {{"qinternals startup", Busy::kContinuous},
                                 {"qi startup", Busy::kContinuous}}),
            (std::vector<std::string>{"'qi planted': not in the table",
                                      "'qinternals startup': 0 sites"}));
}

// A /* inside a line comment, a string or after a quote character hides no site, and a call in a
// comment after a quote character or a digit separator is not one.
TEST(BusyCoverageTest, CommentMarkersInLiteralsHideNoSite) {
  const Scan scan = ScanText(
      "// A /* in a line comment.\n"
      "timer_ = workers.Every(kPeriod, workers::Pool::kIo, L\"after comment\", Task());\n"
      "Log(L\"a /* in a string\");\n"
      "static_cast<void>(workers.Submit(workers::Pool::kIo, L\"after string\", Task()));\n"
      "if (c == '\"') { /* Submit(workers::Pool::kIo, L\"commented\", Task()); */ }\n"
      "static_cast<void>(workers.Submit(workers::Pool::kIo, L\"after quote\", Task()));  // */\n"
      "constexpr int kTicks = 1'000;  // 'x' Submit(workers::Pool::kIo, L\"in comment\", "
      "Task());\n");
  std::vector<std::string> names;
  std::ranges::transform(scan.sites, std::back_inserter(names), &Site::name);
  EXPECT_EQ(names, (std::vector<std::string>{"after comment", "after string", "after quote"}));
  EXPECT_EQ(scan.unnamed, std::vector<std::string>{});
}

// A quote or a /* inside a raw string, and a line splice inside a string, hide no site; a line
// comment ending in a backslash continues onto the next line, so a call there is not one.
TEST(BusyCoverageTest, RawStringsAndLineSplicesHideNoSite) {
  const Scan scan = ScanText(
      "auto raw = R\"(a\"b /*)\"; static_cast<void>(w.Submit(P, L\"after raw\", T()));\n"
      "auto delimited = LR\"x(a)\" /*)x\";\n"
      "static_cast<void>(w.Submit(P, L\"after delimited\", T()));  // */\n"
      "auto spliced = \"a\\\n/* b\";\n"
      "static_cast<void>(w.Submit(P, L\"after splice\", T()));  // */\n"
      "// A comment ending in a backslash \\\n"
      "static_cast<void>(w.Submit(P, L\"continued comment\", T()));\n");
  std::vector<std::string> names;
  std::ranges::transform(scan.sites, std::back_inserter(names), &Site::name);
  EXPECT_EQ(names, (std::vector<std::string>{"after raw", "after delimited", "after splice"}));
  EXPECT_EQ(scan.unnamed, std::vector<std::string>{});
}

}  // namespace
}  // namespace qi::controllers
