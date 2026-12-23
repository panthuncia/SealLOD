#pragma once

// The measured times of a longest-first compile loop against the costs it ordered by, per kind of compile. Kinds whose seconds
// per cost differ have costs weighted wrongly against each other.

#include <chrono>
#include <cstdint>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

#include <spdlog/spdlog.h>

namespace br {

	class CompileCostReport {
	public:
		// Runs one item and counts it. Thread-safe.
		template<class Run>
		void Time(const std::string& kind, uint64_t cost, const Run& run) {
			const auto start = std::chrono::steady_clock::now();
			run();
			const std::chrono::duration<double> seconds = std::chrono::steady_clock::now() - start;
			// A shader store hit takes milliseconds: only compiles say what a compile costs.
			if (seconds < kLeastCompile) return;
			std::scoped_lock lock(m_mutex);
			Kind& entry = m_kinds[kind];
			++entry.compiles;
			entry.cost += static_cast<double>(cost);
			entry.seconds += seconds.count();
			entry.longest = seconds.count() > entry.longest ? seconds.count() : entry.longest;
		}

		// One line per kind that compiled anything; none on a warm run.
		void Log(std::string_view loop) const {
			std::scoped_lock lock(m_mutex);
			for (const auto& [kind, entry] : m_kinds) {
				spdlog::info("Compile costs, {}: {}: {} compiles, {:.1f} s (longest {:.1f} s), {:.3f} s per 100k of estimated cost", loop, kind,
					entry.compiles, entry.seconds, entry.longest, entry.cost > 0.0 ? entry.seconds * 1e5 / entry.cost : 0.0);
			}
		}

	private:
		static constexpr std::chrono::duration<double> kLeastCompile{ 0.5 };
		struct Kind {
			uint64_t compiles = 0;
			double cost = 0.0;
			double seconds = 0.0;
			double longest = 0.0;
		};
		mutable std::mutex m_mutex;
		std::map<std::string, Kind> m_kinds;
	};

} // namespace br
