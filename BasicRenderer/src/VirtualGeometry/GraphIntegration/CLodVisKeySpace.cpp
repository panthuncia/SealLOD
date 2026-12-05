#include "BasicRenderer/Extensions/VirtualGeometry/CLodVisKeySpace.h"

#include <algorithm>

#include <spdlog/spdlog.h>

namespace clod {

	namespace {
		bool Overlaps(const VisKeyRange& a, uint64_t base, uint64_t end) {
			return base < a.End() && a.base < end;
		}
	}

	bool CLodVisKeySpace::ConfigureInternal(uint32_t maxVisibleClusters, uint32_t maxReyesPatches) {
		const uint64_t end = uint64_t{maxVisibleClusters} + uint64_t{maxReyesPatches};
		if (end > kVisKeyExternalBase) {
			spdlog::warn("CLod visibility keys: {} clusters and {} Reyes patches need ids up to {:#x}, past the external base {:#x}; "
				"ids from there may collide with external producers", maxVisibleClusters, maxReyesPatches, end, kVisKeyExternalBase);
			return false;
		}
		m_clusters = {0u, maxVisibleClusters};
		m_reyesPatches = {maxVisibleClusters, maxReyesPatches};
		return true;
	}

	std::optional<VisKeyRange> CLodVisKeySpace::ReserveExternal(std::string_view owner, uint32_t count,
		std::optional<uint32_t> fixedBase) {
		if (count == 0u) {
			spdlog::error("CLod visibility keys: '{}' asked for an empty range", owner);
			return std::nullopt;
		}
		// The other owners' ranges, in order. The owner's own range is replaced, so it does not block the new one.
		std::vector<VisKeyRange> taken;
		for (const auto& external : m_external)
			if (external.owner != owner) taken.push_back(external.range);
		std::sort(taken.begin(), taken.end(), [](const VisKeyRange& a, const VisKeyRange& b) { return a.base < b.base; });

		uint64_t base = kVisKeyExternalBase;
		if (fixedBase) {
			base = *fixedBase;
			if (base < kVisKeyExternalBase) {
				spdlog::error("CLod visibility keys: '{}' asked for base {:#x}, below the external base {:#x}", owner, base,
					kVisKeyExternalBase);
				return std::nullopt;
			}
			for (const auto& range : taken) {
				if (Overlaps(range, base, base + count)) {
					spdlog::error("CLod visibility keys: '{}' asked for [{:#x}, {:#x}), which overlaps another producer's [{:#x}, {:#x})",
						owner, base, base + count, range.base, range.End());
					return std::nullopt;
				}
			}
		}
		else {
			// The lowest gap that fits.
			for (const auto& range : taken) {
				if (Overlaps(range, base, base + count)) base = range.End();
			}
		}
		if (base + count > kVisKeyClusterLimit) {
			spdlog::error("CLod visibility keys: '{}' asked for {} ids, which do not fit below {:#x} (from {:#x})", owner, count,
				kVisKeyClusterLimit, base);
			return std::nullopt;
		}

		const VisKeyRange reserved{static_cast<uint32_t>(base), count};
		const auto existing = std::find_if(m_external.begin(), m_external.end(),
			[&](const ExternalRange& external) { return external.owner == owner; });
		if (existing != m_external.end()) existing->range = reserved;
		else m_external.push_back({std::string(owner), reserved});
		return reserved;
	}

	void CLodVisKeySpace::ReleaseExternal(std::string_view owner) {
		std::erase_if(m_external, [&](const ExternalRange& external) { return external.owner == owner; });
	}

	std::optional<VisKeyRange> CLodVisKeySpace::FindExternal(std::string_view owner) const {
		for (const auto& external : m_external)
			if (external.owner == owner) return external.range;
		return std::nullopt;
	}

} // namespace clod
