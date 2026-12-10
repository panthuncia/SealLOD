#pragma once

// ParallelFor(count, body): runs body(i) for every i in [0, count) on a few threads. The tests use it for their independent
// case sweeps: each case writes its own result slot, and the caller reduces the slots in index order afterwards, so results
// and failure messages do not depend on the thread count. Threads: the hardware's, or BR_TEST_THREADS (1 runs inline, for
// debugging). An exception from a body is rethrown after every thread has stopped: the one of the lowest index.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace slab {

	inline unsigned ParallelForThreads() {
		if (const char* env = std::getenv("BR_TEST_THREADS")) {
			const int n = std::atoi(env);
			if (n > 0) {
				return static_cast<unsigned>(n);
			}
		}
		return (std::max)(1u, std::thread::hardware_concurrency());
	}

	template <class Body>
	void ParallelFor(size_t count, Body&& body) {
		const unsigned threads = static_cast<unsigned>((std::min<size_t>)(ParallelForThreads(), count));
		if (threads <= 1) {
			for (size_t i = 0; i < count; ++i) {
				body(i);
			}
			return;
		}
		std::atomic<size_t> next{ 0 };
		std::mutex errorMutex;
		std::exception_ptr error;
		size_t errorIndex = count;
		const auto work = [&] {
			for (size_t i = next++; i < count; i = next++) {
				try {
					body(i);
				} catch (...) {
					const std::lock_guard<std::mutex> lock(errorMutex);
					if (i < errorIndex) {
						errorIndex = i;
						error = std::current_exception();
					}
				}
			}
		};
		std::vector<std::thread> pool;
		pool.reserve(threads - 1);
		for (unsigned t = 1; t < threads; ++t) {
			pool.emplace_back(work);
		}
		work();
		for (std::thread& thread : pool) {
			thread.join();
		}
		if (error) {
			std::rethrow_exception(error);
		}
	}

} // namespace slab
