#include <BasicRenderer/Streaming/MemoryBoundedTasks.h>

#include <BasicRenderer/Streaming/TaskScheduler.h>

#include <algorithm>
#include <mutex>
#include <new>
#include <numeric>
#include <vector>

#include <windows.h>
#include <psapi.h>

#include <spdlog/spdlog.h>

namespace br {

namespace {
	std::uint64_t PrivateBytes()
	{
		PROCESS_MEMORY_COUNTERS_EX counters{};
		counters.cb = sizeof(counters);
		return GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)) ? counters.PrivateUsage : 0u;
	}
}

MemoryBoundedResult RunWithinMemory(std::string_view name, std::span<const MemoryBoundedItem> items, const MemoryBoundedOptions& options,
	const std::function<void(std::size_t, bool)>& run)
{
	MemoryBoundedResult result;
	std::mutex mutex;
	std::vector<std::size_t> outOfMemory;
	bool draining = false; // nothing starts until the items beside one that ran out of memory are done
	const auto runItem = [&](std::size_t index) {
		try {
			run(index, false);
		}
		catch (const std::bad_alloc&) {
			std::lock_guard lock(mutex);
			outOfMemory.push_back(index);
			draining = true;
		}
	};

	TaskSchedulerManager& scheduler = TaskSchedulerManager::GetInstance();
	if (options.budgetBytes == 0u) {
		scheduler.ParallelFor(name, items.size(), runItem);
	}
	else {
		// Most work first, so that the biggest builds do not end up alone at the tail. Each that finishes starts what then fits. They are tasks on the
		// scheduler's workers, so their own ParallelFors share those workers instead of oversubscribing.
		std::vector<std::size_t> order(items.size());
		std::iota(order.begin(), order.end(), std::size_t{ 0 });
		std::ranges::stable_sort(order, std::greater{}, [&](std::size_t index) { return items[index].work; });
		std::vector<bool> taken(order.size(), false);
		std::size_t firstUntaken = 0, running = 0;
		std::uint64_t admittedBytes = 0;
		const std::size_t jobLimit = options.jobs != 0u ? options.jobs : SIZE_MAX;
		const std::size_t workerCount = (std::max)(std::size_t{ 1 }, static_cast<std::size_t>(scheduler.WorkerCount()) + 1u);
		const auto held = [&] { return options.heldBytes ? options.heldBytes() : PrivateBytes(); };

		std::function<void(const TaskSchedulerManager::SpawnFunction&)> admit = [&](const TaskSchedulerManager::SpawnFunction& spawn) {
			std::vector<std::size_t> admitted;
			{
				std::lock_guard lock(mutex);
				while (firstUntaken < order.size() && taken[firstUntaken]) ++firstUntaken;
				if (running == 0u) draining = false;
				const bool full = running != 0u && firstUntaken < order.size() && (draining || held() > options.budgetBytes);
				// A smaller item may overtake one that does not fit yet only while there are idle workers: letting small ones keep the budget full starved the
				// large ones until the end, where they ran alone.
				bool largerWaiting = false;
				for (std::size_t i = firstUntaken; i < order.size() && running < jobLimit && !full; ++i) {
					if (taken[i]) continue;
					const std::uint64_t bytes = items[order[i]].bytes;
					if (running != 0u && admittedBytes + bytes > options.budgetBytes) {
						largerWaiting = true;
						continue;
					}
					if (largerWaiting && running >= workerCount) break;
					taken[i] = true;
					++running;
					admittedBytes += bytes;
					result.peakEstimatedBytes = (std::max)(result.peakEstimatedBytes, admittedBytes);
					admitted.push_back(order[i]);
				}
			}
			for (const std::size_t index : admitted) {
				spawn([&, index] {
					runItem(index);
					{
						std::lock_guard lock(mutex);
						admittedBytes -= items[index].bytes;
						--running;
					}
					admit(spawn);
				});
			}
		};
		scheduler.RunTaskGroup(name, admit);
	}

	std::ranges::sort(outOfMemory);
	result.retried = outOfMemory.size();
	if (!outOfMemory.empty()) spdlog::warn("{}: {} of {} ran out of memory and are tried again, one at a time", name, outOfMemory.size(), items.size());
	for (const std::size_t index : outOfMemory) run(index, true);
	return result;
}

std::uint64_t DefaultBuildMemoryBudget()
{
	MEMORYSTATUSEX status{};
	status.dwLength = sizeof(status);
	std::uint64_t limit = GlobalMemoryStatusEx(&status) ? status.ullAvailPhys : 0u;
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION job{};
	if (QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &job, sizeof(job), nullptr)) {
		const auto atMost = [&](DWORD flag, std::uint64_t bytes) {
			if ((job.BasicLimitInformation.LimitFlags & flag) != 0u && bytes != 0u) limit = limit == 0u ? bytes : (std::min)(limit, bytes);
		};
		atMost(JOB_OBJECT_LIMIT_JOB_MEMORY, job.JobMemoryLimit);
		atMost(JOB_OBJECT_LIMIT_PROCESS_MEMORY, job.ProcessMemoryLimit);
	}
	return limit / 4u * 3u;
}

}
