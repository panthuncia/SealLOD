#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

namespace br {

// Builds that each take much memory, run side by side only as far as memory allows.
struct MemoryBoundedItem {
	std::uint64_t bytes = 0; // estimate of what it holds at its peak
	std::uint64_t work = 0;  // those with more start first
};

struct MemoryBoundedOptions {
	// 0: no bound. Else an item starts only while the estimates of the running ones and its own fit, and while the process holds no more than this, whatever
	// the estimates say. One always runs.
	std::uint64_t budgetBytes = 0;
	std::size_t jobs = 0; // most items at once; 0: no limit
	std::function<std::uint64_t()> heldBytes; // what the process holds; unset: its private bytes
};

struct MemoryBoundedResult {
	std::uint64_t peakEstimatedBytes = 0;
	std::size_t retried = 0;
};

// Calls run(index, alone) for every item, on the scheduler's workers. An item that throws std::bad_alloc is called again with alone = true once all others are
// done, one at a time, and until the running ones have finished nothing else starts. What is thrown then, and any other exception, reaches the caller.
MemoryBoundedResult RunWithinMemory(std::string_view name, std::span<const MemoryBoundedItem> items, const MemoryBoundedOptions& options,
	const std::function<void(std::size_t index, bool alone)>& run);

// Three quarters of the free physical memory, and no more than three quarters of what the process's job may commit.
std::uint64_t DefaultBuildMemoryBudget();

}
