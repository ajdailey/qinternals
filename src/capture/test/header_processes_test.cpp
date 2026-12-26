// HeaderProcesses: each kind of event is compared by the process or thread its data names, and
// events that name none are not counted.

#include "qi/capture/header_processes.h"

#include <gtest/gtest.h>

#include <cstdint>

#include "qi/capture/raw_record.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {
namespace {

constexpr std::uint32_t kPid = 700;
constexpr std::uint32_t kParent = 500;
constexpr std::uint32_t kOther = 900;
constexpr std::uint32_t kSystem = 4;

[[nodiscard]] native::EtwEvent By(std::uint32_t pid, std::uint32_t tid = 1) {
  native::EtwEvent event;
  event.pid = pid;
  event.tid = tid;
  return event;
}

[[nodiscard]] RawRecord Of(Operation operation) {
  RawRecord record;
  record.operation = operation;
  record.pid = kPid;
  record.info2 = kParent;
  record.tid = 1;
  return record;
}

TEST(HeaderProcessesTest, EachKindIsComparedByWhatItsDataNames) {
  HeaderProcesses processes;
  EXPECT_EQ(processes.Text(), L"");
  const RawRecord start = Of(Operation::kProcessStart);
  processes.Count(By(kParent), start);
  processes.Count(By(kParent), start);
  processes.Count(By(kPid), start);  // The child does not start itself.
  const RawRecord exit = Of(Operation::kProcessStop);
  processes.Count(By(kPid), exit);
  processes.Count(By(kOther), exit);
  const RawRecord sent = Of(Operation::kTcpSend);
  processes.Count(By(kPid), sent);
  processes.Count(By(kSystem), sent);
  processes.Count(By(0), Of(Operation::kUdpReceive));
  processes.Count(By(kOther), sent);
  const RawRecord read = Of(Operation::kFileRead);
  processes.Count(By(kPid), read);
  processes.Count(By(kPid, 2), read);
  EXPECT_EQ(processes.Text(),
            L"file operation 1/0/1, process start 2/0/1, process exit 1/0/1, network 1/2/1");
}

TEST(HeaderProcessesTest, AnEventThatNamesNoProcessIsNotCounted) {
  HeaderProcesses processes;
  for (const Operation operation :
       {Operation::kFileName, Operation::kFileOperationEnd, Operation::kRegOpenKey,
        Operation::kRegKeyName, Operation::kUserStack, Operation::kKernelProcessStart}) {
    processes.Count(By(kOther, 2), Of(operation));
  }
  EXPECT_EQ(processes.Text(), L"");
}

}  // namespace
}  // namespace qi::capture
