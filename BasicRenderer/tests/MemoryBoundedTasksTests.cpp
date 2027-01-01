// br::RunWithinMemory: what starts, when, and what happens to an item that runs out of memory. No device, and no real memory pressure.
#include <BasicRenderer/Streaming/MemoryBoundedTasks.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>
#include <vector>

#include <windows.h>

using namespace std::chrono_literals;

namespace {
int g_failures = 0;
void Expect(bool condition, const char* what)
{
	if (condition) return;
	++g_failures;
	std::printf("FAILED: %s\n", what);
}

// What runs at once.
struct Running {
	std::mutex mutex;
	std::uint64_t bytes = 0, mostBytes = 0;
	std::size_t count = 0, most = 0;
	void Start(std::uint64_t size)
	{
		std::lock_guard lock(mutex);
		mostBytes = (std::max)(mostBytes, bytes += size);
		most = (std::max)(most, ++count);
	}
	void End(std::uint64_t size)
	{
		std::lock_guard lock(mutex);
		bytes -= size;
		--count;
	}
};

void TestEstimates()
{
	std::vector<br::MemoryBoundedItem> items(24, { .bytes = 3u, .work = 1u });
	items[7] = { .bytes = 50u, .work = 9u }; // more than the budget: it runs, alone
	Running running;
	std::vector<std::atomic<int>> calls(items.size());
	std::atomic<bool> besideLarge = false;
	const br::MemoryBoundedResult result = br::RunWithinMemory("test", items, { .budgetBytes = 10u, .heldBytes = [] { return std::uint64_t{ 0 }; } }, [&](std::size_t i, bool alone) {
		++calls[i];
		running.Start(items[i].bytes);
		std::this_thread::sleep_for(5ms);
		if (i == 7u && running.most != 1u) besideLarge = true;
		if (alone) besideLarge = true;
		running.End(items[i].bytes);
	});
	Expect(std::ranges::all_of(calls, [](const auto& n) { return n == 1; }), "every item runs once");
	Expect(!besideLarge, "an item over the budget runs, with nothing beside it");
	Expect(running.most == 3u, "three items of 3 fit a budget of 10 at once, and no more");
	Expect(result.peakEstimatedBytes == 50u && result.retried == 0u, "the largest estimate is reported, and nothing was tried again");
}

// Estimates far too low: by them two items fit at once, but each holds more than the budget.
void TestHeldMemory()
{
	const std::vector<br::MemoryBoundedItem> items(20, { .bytes = 50u, .work = 1u });
	std::atomic<std::uint64_t> held = 0;
	std::atomic<bool> firstRuns = false, startedBeside = false;
	std::atomic<int> done = 0;
	(void)br::RunWithinMemory("test", items, { .budgetBytes = 100u, .heldBytes = [&] { return held.load(); } }, [&](std::size_t i, bool) {
		held += 101u;
		if (i == 0u) firstRuns = true;
		if (i >= 2u && firstRuns) startedBeside = true; // 0 and 1 start together, when nothing is held yet
		std::this_thread::sleep_for(i == 0u ? 60ms : i == 1u ? 20ms : 1ms);
		if (i == 0u) firstRuns = false;
		held -= 101u;
		++done;
	});
	Expect(!startedBeside, "nothing starts while the process holds more than the budget");
	Expect(done == 20, "all run in the end");
}

void TestOrder()
{
	const std::vector<br::MemoryBoundedItem> items{ { 1u, 2u }, { 1u, 9u }, { 1u, 5u }, { 1u, 9u } };
	std::vector<std::size_t> order;
	(void)br::RunWithinMemory("test", items, { .budgetBytes = 10u, .jobs = 1u, .heldBytes = [] { return std::uint64_t{ 0 }; } }, [&](std::size_t i, bool) { order.push_back(i); });
	Expect(order == std::vector<std::size_t>{ 1u, 3u, 2u, 0u }, "most work first, one job at a time");
}

void TestOutOfMemory(std::uint64_t budget)
{
	// 0 runs out at once; 1 is still running; the others may not start beside 1, and 0 comes again when all are done.
	std::vector<br::MemoryBoundedItem> items(8, { .bytes = 5u, .work = 1u });
	items[0].work = 9u;
	items[1].work = 8u;
	std::atomic<int> running = 0, done = 0, firstCalls = 0, secondCalls = 0;
	std::atomic<bool> failed = false, secondDone = false, startedBeside = false, notAlone = false;
	const auto run = [&](std::size_t i, bool alone) {
		struct Count {
			std::atomic<int>& n;
			explicit Count(std::atomic<int>& of) : n(of) { ++n; }
			~Count() { --n; }
		} count(running);
		if (i == 0u) {
			++(alone ? secondCalls : firstCalls);
			if (!alone) {
				failed = true;
				throw std::bad_alloc();
			}
			if (running != 1 || done != 7) notAlone = true;
			return;
		}
		if (alone) notAlone = true;
		if (i == 1u) {
			std::this_thread::sleep_for(50ms);
			secondDone = true;
		}
		else if (failed && !secondDone) startedBeside = true;
		++done;
	};
	const br::MemoryBoundedResult result = br::RunWithinMemory("test", items, { .budgetBytes = budget, .heldBytes = [] { return std::uint64_t{ 0 }; } }, run);
	Expect(firstCalls == 1 && secondCalls == 1 && result.retried == 1u, "an item that ran out of memory is tried once more");
	Expect(!notAlone, "it is tried again alone, after all others");
	if (budget != 0u) Expect(!startedBeside, "nothing starts beside what still runs after a refused request");

	bool reached = false;
	try {
		(void)br::RunWithinMemory("test", items, { .budgetBytes = budget }, [](std::size_t i, bool) { if (i == 3u) throw std::bad_alloc(); });
	}
	catch (const std::bad_alloc&) {
		reached = true;
	}
	Expect(reached, "a second refusal reaches the caller");
	reached = false;
	try {
		(void)br::RunWithinMemory("test", items, { .budgetBytes = budget }, [](std::size_t i, bool) { if (i == 3u) throw std::runtime_error("other"); });
	}
	catch (const std::runtime_error&) {
		reached = true;
	}
	Expect(reached, "another exception reaches the caller");
}

void TestJobLimit()
{
	Expect(br::DefaultBuildMemoryBudget() > 0u, "there is a budget");
	const HANDLE job = CreateJobObjectW(nullptr, nullptr);
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
	limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_JOB_MEMORY;
	limits.JobMemoryLimit = std::size_t{ 1 } << 30u;
	const bool made = job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) && AssignProcessToJobObject(job, GetCurrentProcess());
	Expect(made, "the test has a job of its own");
	Expect(br::DefaultBuildMemoryBudget() <= (std::uint64_t{ 3 } << 28u), "the budget is at most three quarters of the job's limit");
}
}

int main()
{
	TaskSchedulerManager::GetInstance().Initialize({ .workerCount = 8, .blockingThreadCount = 1, .staticConcurrency = 1, .shaderConcurrency = 1, .reserveRenderCpu = false });
	TestEstimates();
	TestHeldMemory();
	TestOrder();
	TestOutOfMemory(10u);
	TestOutOfMemory(0u);
	TestJobLimit();
	TaskSchedulerManager::GetInstance().Cleanup();
	if (g_failures == 0) std::printf("PASSED\n");
	return g_failures == 0 ? 0 : 1;
}
