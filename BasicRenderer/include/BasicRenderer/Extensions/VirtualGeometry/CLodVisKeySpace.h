#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The visibility key's cluster field, as CLod declares it. A key packs 31 depth bits, 26 cluster bits and 7 triangle bits
// (shaders/include/visibilityPacking.hlsli). CLod's own ids sit below kVisKeyExternalBase: its clusters from 0, then its
// Reyes patches from the cluster capacity. A host hands the range above it to other producers (SARP grass), each through
// ReserveExternal, so two producers never write the same ids. HLSL: CLodShaders/include/clodVisKeySpace.hlsli (Plugins/ClusterLOD/shaders/include).
namespace clod {

	inline constexpr uint32_t kVisKeyClusterBits = 26u;
	inline constexpr uint32_t kVisKeyTriangleBits = 7u;
	inline constexpr uint32_t kVisKeyDepthShift = kVisKeyClusterBits + kVisKeyTriangleBits; // 33
	inline constexpr uint32_t kVisKeyClusterLimit = 1u << kVisKeyClusterBits;               // 0x04000000
	inline constexpr uint32_t kVisKeyExternalBase = 0x02000000u;

	struct VisKeyRange {
		uint32_t base = 0;
		uint32_t count = 0;
		constexpr uint32_t End() const { return base + count; }
		bool operator==(const VisKeyRange&) const = default;
	};

	class CLodVisKeySpace {
	public:
		// Lays out CLod's own ranges: clusters at [0, maxVisibleClusters), Reyes patches right after. False (and logged) when
		// they would reach kVisKeyExternalBase; the ranges are then left as they were.
		bool ConfigureInternal(uint32_t maxVisibleClusters, uint32_t maxReyesPatches);
		VisKeyRange Clusters() const { return m_clusters; }
		VisKeyRange ReyesPatches() const { return m_reyesPatches; }

		// A range of count ids at or above kVisKeyExternalBase for owner. With fixedBase the range must start there (a
		// producer whose shaders hard-code their base); otherwise the lowest free range is used. Nullopt (logged) when it
		// overlaps another owner's range or passes kVisKeyClusterLimit. Reserving again under the same owner replaces its
		// range.
		std::optional<VisKeyRange> ReserveExternal(std::string_view owner, uint32_t count,
			std::optional<uint32_t> fixedBase = std::nullopt);
		void ReleaseExternal(std::string_view owner);
		std::optional<VisKeyRange> FindExternal(std::string_view owner) const;

	private:
		struct ExternalRange {
			std::string owner;
			VisKeyRange range;
		};
		VisKeyRange m_clusters{};
		VisKeyRange m_reyesPatches{};
		std::vector<ExternalRange> m_external;
	};

} // namespace clod
