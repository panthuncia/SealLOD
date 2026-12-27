#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string_view>

#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <spdlog/spdlog.h>

namespace br::render {

// When a published state whose build failed is built again. A version of the state graph that failed stays failed, and asking for
// its revision again returns it, so whoever posts the state posts a new revision of it, and of each version it needs that failed
// too (VersionedBufferFamily::RetireFailed). This holds the wait before that: 250 ms, doubled up to 4 s while it keeps failing,
// because a failure that persists must not cost a full build every frame. Not synchronized: one per state, used by its poster.
class StateBuildRetry {
public:
	using Clock = std::chrono::steady_clock;

	// Whether a version ended without being built.
	[[nodiscard]] static constexpr bool Ended(ArtifactReadiness readiness) noexcept {
		return readiness == ArtifactReadiness::Failed || readiness == ArtifactReadiness::Cancelled || readiness == ArtifactReadiness::Superseded;
	}
	// The same of a requested version, or of the newest one posted to an address: that has no generation, so its revision names
	// it. Reads the graph's published view, not its mutex.
	[[nodiscard]] static bool Ended(const RendererStateRequestService& requests, const ArtifactVersionID& version) {
		if (version.revision == 0) return false;
		const auto snapshot = version.generation != 0 ? requests.Snapshot(version) : requests.Snapshot(version.address);
		return snapshot.revision == version.revision && Ended(snapshot.readiness);
	}
	// The wait after this many failures in a row before the one at hand.
	[[nodiscard]] static constexpr std::chrono::milliseconds Delay(std::uint32_t failures) noexcept {
		return std::chrono::milliseconds(250) * (1u << (std::min)(failures, 4u));
	}

	// A build failed: starts the wait, and returns it.
	std::chrono::milliseconds Failed(Clock::time_point now) {
		const auto delay = Delay(m_failures++);
		m_retryAt = now + delay;
		return delay;
	}
	void Succeeded() noexcept { m_failures = 0; }
	[[nodiscard]] bool WaitOver(Clock::time_point now) const noexcept { return now >= m_retryAt; }
	[[nodiscard]] std::uint32_t Failures() const noexcept { return m_failures; }  // in a row

	// Called each frame (or each attempt to publish) with the newest root posted and the revision published so far. True once the
	// root has failed and the wait is over, until a newer one is posted.
	[[nodiscard]] bool Due(const RendererStateRequestService& requests, const ArtifactVersionID& root, std::uint64_t publishedRevision,
		std::string_view name) {
		if (root.revision == 0) return false;
		if (root.revision <= publishedRevision) {
			Succeeded();
			return false;
		}
		const auto now = Clock::now();
		if (root.revision != m_failedRevision) {
			if (!Ended(requests, root)) return false;
			m_failedRevision = root.revision;
			// A root posted during the wait, because its source changed, does not lengthen the wait when it fails too.
			if (WaitOver(now)) {
				const auto delay = Failed(now);
				spdlog::warn("{} revision {} failed to build ({} in a row); building it again in {} ms", name, root.revision, m_failures,
					delay.count());
			}
		}
		return WaitOver(now);
	}

private:
	std::uint32_t m_failures = 0;
	Clock::time_point m_retryAt{};
	std::uint64_t m_failedRevision = 0;
};

} // namespace br::render
