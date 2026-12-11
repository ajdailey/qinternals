void Bad() {
  // ruleid: threads-through-workers
  std::thread worker([] {});
  // ruleid: threads-through-workers
  std::jthread loop{Run};
  // ruleid: threads-through-workers
  auto result = std::async(std::launch::async, Compute);
  // ruleid: threads-through-workers
  std::vector<std::thread> pool;
  // ruleid: threads-through-workers
  thread unqualified(Run);
  // ruleid: threads-through-workers
  jthread braced{Run};
  // ruleid: threads-through-workers
  thread([] {}).detach();
  // ruleid: threads-through-workers
  std::vector<thread> unqualified_pool;
  // ruleid: threads-through-workers
  auto later = async(launch::async, Compute);
  // ruleid: threads-through-workers
  std::sort(std::execution::par, values.begin(), values.end());
  // ruleid: threads-through-workers
  std::for_each(std::execution::par_unseq, values.begin(), values.end(), Visit);
  // ruleid: threads-through-workers
  auto task = concurrency::create_task(Compute);
  // ruleid: threads-through-workers
  auto unqualified_task = create_task(Compute);
  // ruleid: threads-through-workers
  parallel_for(0, 10, Visit);
  // ruleid: threads-through-workers
  ThreadPool::RunAsync(handler);
  // ruleid: threads-through-workers
  co_await winrt::resume_background();
  // ruleid: threads-through-workers
  HANDLE thread = CreateThread(nullptr, 0, Proc, nullptr, 0, nullptr);
  // ruleid: threads-through-workers
  const auto handle = ::_beginthreadex(nullptr, 0, Proc, nullptr, 0, nullptr);
  // ruleid: threads-through-workers
  PTP_WORK work = CreateThreadpoolWork(Callback, nullptr, nullptr);
  // ruleid: threads-through-workers
  SubmitThreadpoolWork(work);
  // ruleid: threads-through-workers
  TrySubmitThreadpoolCallback(Callback, nullptr, nullptr);
  // ruleid: threads-through-workers
  QueueUserWorkItem(Proc, nullptr, 0);
  // ruleid: threads-through-workers
  CreateTimerQueueTimer(&timer, nullptr, Callback, nullptr, 0, 100, 0);
  // ruleid: threads-through-workers
  const auto url = L"http://example.invalid"; std::thread after_string(Run);
  // ruleid: threads-through-workers
  /* // */ std::thread after_block_comment(Run);
  // ruleid: threads-through-workers
  Log(L"started"); std::thread after_log(Run);
  // ruleid: threads-through-workers
  s::thread aliased(Run);
  // ruleid: threads-through-workers
  s::jthread aliased_braced{Run};
  // ruleid: threads-through-workers
  auto aliased_result = s::async(s::launch::async, Compute);
  // ruleid: threads-through-workers
  std::thread default_constructed;
  // ruleid: threads-through-workers
  workers_.emplace_back(std::thread(Run));
  // ruleid: threads-through-workers
  std::map<int, std::jthread> by_id;
  // ruleid: threads-through-workers
  std::vector<std::pair<int, std::jthread>> pairs;
  // ruleid: threads-through-workers
  std::tuple<std::jthread, int> tuple;
  // ruleid: threads-through-workers
  std::array<std::jthread, 4> fixed;
  // ruleid: threads-through-workers
  std::pair<std::unique_ptr<Foo>, std::jthread> owned;
  // ruleid: threads-through-workers
  std::map<std::basic_string<wchar_t>, std::jthread> by_name;
  // ruleid: threads-through-workers
  std::pair<std::function<void()>, std::jthread> with_function;
  // ruleid: threads-through-workers
  std::map<decltype(key), std::jthread> by_key;
  // ruleid: threads-through-workers
  std::jthread c, d;
  // ruleid: threads-through-workers
  auto many = std::make_unique<std::jthread[]>(4);
  // ruleid: threads-through-workers
  std::unique_ptr<std::jthread[]> owned_array;
  // ruleid: threads-through-workers
  std::jthread const east(Run);
}

namespace s = std;
// ruleid: threads-through-workers
using Worker = std::jthread;
// ruleid: threads-through-workers
using Unqualified = thread;
// ruleid: threads-through-workers
using namespace std::execution;
// ruleid: threads-through-workers
namespace ex = std::execution;

// ruleid: threads-through-workers
#include <execution>
// ruleid: threads-through-workers
#include <ppltasks.h>
// ok: threads-through-workers
#include <thread>

void Good(Workers& workers) {
  // ok: threads-through-workers
  workers.SubmitCpu(Compute);
  // ok: threads-through-workers
  const auto id = std::this_thread::get_id();
  // ok: threads-through-workers
  CreateRemoteThread(process, nullptr, 0, FreeLibrary, module, 0, nullptr);
  // ok: threads-through-workers
  service.async(request);
  // ok: threads-through-workers
  const auto name = thread_name;
  // ok: threads-through-workers
  Refresh();  // a trailing comment may name std::thread t(Run);
  // ok: threads-through-workers
  Log(L"capture thread started (session {})", session);
  // ok: threads-through-workers
  /* the consumer thread runs (ProcessTrace blocks) */
  // ok: threads-through-workers
  // A comment may name std::thread and CreateThread(.
}

// ok: threads-through-workers
void Join(std::jthread& worker);
// ok: threads-through-workers
void Inspect(const std::thread* worker, std::jthread&& moved);
// ok: threads-through-workers
using ThreadHandle = std::jthread::native_handle_type;
// ok: threads-through-workers
std::thread::id owner;
// ok: threads-through-workers
std::map<std::thread::id, int> by_thread;
// ok: threads-through-workers
const BOOL duplicated = DuplicateHandle(process, thread, process, &copy, 0, FALSE, 0);
// ok: threads-through-workers
const auto processors = std::thread::hardware_concurrency();
// ok: threads-through-workers
const auto self = std::this_thread::get_id();
