// NetworkTexts with the words qi.rc gives them, for the cli tests.

#pragma once

#include "qi/cli/network_output.h"

namespace qi::cli::test {

[[nodiscard]] inline NetworkTexts MockNetworkTexts() {
  NetworkTexts texts;
  texts.line = L"{0:<24} pid: {1:<6} {2:<5} {3:<30} {4:<30} {5:<12} {6}";
  texts.csv_header =
      L"Process,PID,Protocol,Local address,Local port,Remote address,Remote port,State,Service,"
      L"Created,Remote name";
  texts.failed = L"qi: endpoint list failed: {}";
  texts.table_failed = L"qi: {0} endpoints could not be read: {1}";
  texts.process = {.no_process = L"(no process)", .exited = L"(exited)"};
  texts.any = L"*:*";
  texts.protocols = {L"TCP", L"TCP6", L"UDP", L"UDP6"};
  texts.states = {
      L"",           L"CLOSED",     L"LISTENING",  L"SYN_SENT", L"SYN_RECEIVED", L"ESTABLISHED",
      L"FIN_WAIT_1", L"FIN_WAIT_2", L"CLOSE_WAIT", L"CLOSING",  L"LAST_ACK",     L"TIME_WAIT",
      L"DELETE_TCB"};
  return texts;
}

}  // namespace qi::cli::test
