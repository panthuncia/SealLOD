#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace org { class Resource; }

// CLod's diagnostics API: what a host's tools (menus, telemetry dumps, pixel picks) may ask CLod, without CLod's ECS tags or
// internal headers. Four parts:
// - the buffers CLod publishes for readback, by variant and name (FindCLodDiagnosticBuffer, CLodDiagnosticBufferLookup);
// - the telemetry request toggle (SetCLodTelemetryRequested);
// - the description of what a visibility key names: its cluster, the cluster's group and meshes, and the material palette the
//   resolve walks (DescribeCLodVisKey and the two functions after it);
// - CLod's debug panels (Dear ImGui), registered with the host's debug panel service.
// The layouts of the telemetry buffers' contents are CLod's telemetry format (BasicRenderer/Extensions/VirtualGeometry/CLodTelemetry.h).
namespace clod {

	// The CLod extension (variant) that published a buffer.
	enum class CLodDiagnosticVariant : std::uint8_t {
		VisibilityBuffer,
		AlphaBlend,
		Shadow,
		RayTracing,
	};

	// The buffers CLod publishes for diagnostics.
	enum class CLodDiagnosticBuffer : std::uint8_t {
		WorkGraphTelemetry,              // CLodWorkGraphTelemetryBufferCount uints
		VisibleClusters,                 // packed visible cluster records
		VisibleClustersCounter,
		Phase1RasterIndirectArgs,        // hardware phase-1 raster arguments
		Phase1RasterHistogram,           // per-bucket cluster counts
		Phase1SwRasterHistogram,
		Phase1SwRasterIndirectArgs,
		Phase1SwVisibleClustersCounter,
		OcclusionReplayState,
		ReyesTelemetryPhase1,
		ReyesTelemetryPhase2,
		DeepVisibilityCounter,
		DeepVisibilityOverflowCounter,
		DeepVisibilityStats,
		VirtualShadowStats,
		VirtualShadowRuntimeState,
	};

	// The buffer a variant published under that name and that is still alive, or null. Builds its lookup at each call: a
	// caller that asks every frame keeps a CLodDiagnosticBufferLookup instead.
	std::shared_ptr<org::Resource> FindCLodDiagnosticBuffer(CLodDiagnosticVariant variant, CLodDiagnosticBuffer buffer);

	// The capacity, in clusters, of the variant's visible cluster buffer; 0 when it has none published.
	std::uint32_t FindCLodVisibleClusterCapacity(CLodDiagnosticVariant variant);

	// A FindCLodDiagnosticBuffer lookup made once and run again and again. Must be reset (assign {}) before the renderer that
	// holds CLod's directory goes. Default constructed, it finds nothing.
	class CLodDiagnosticBufferLookup {
	public:
		CLodDiagnosticBufferLookup();
		CLodDiagnosticBufferLookup(CLodDiagnosticVariant variant, CLodDiagnosticBuffer buffer);
		~CLodDiagnosticBufferLookup();
		CLodDiagnosticBufferLookup(CLodDiagnosticBufferLookup&& other) noexcept;
		CLodDiagnosticBufferLookup& operator=(CLodDiagnosticBufferLookup&& other) noexcept;
		CLodDiagnosticBufferLookup(const CLodDiagnosticBufferLookup&) = delete;
		CLodDiagnosticBufferLookup& operator=(const CLodDiagnosticBufferLookup&) = delete;

		std::shared_ptr<org::Resource> Find() const;

	private:
		struct Query;
		std::unique_ptr<Query> m_query;
	};

	// Who asks CLod to fill its work graph telemetry. Each requester owns one bit, and CLod fills the telemetry while any bit is
	// set: a menu that re-decides every frame cannot cancel a debug requester.
	enum class CLodTelemetryRequester : std::uint32_t {
		Menu = 1u << 0,
		VisibilityDebug = 1u << 1,
		VirtualShadowDebug = 1u << 2,
	};
	void SetCLodTelemetryRequested(CLodTelemetryRequester requester, bool requested);
	bool IsCLodTelemetryRequested();

	inline constexpr std::uint32_t kCLodDiagnosticInvalid = 0xFFFFFFFFu;

	// CLod's readback tables a description walks, as raw rows (a span may be empty: that step then stops or is skipped).
	struct CLodVisKeyTables {
		std::span<const std::byte> visibleClusters;         // packed visible cluster records (uint4)
		std::span<const std::byte> visibleClusterSideBand;  // uint2 per visible cluster: assembly transform, palette index
		std::span<const std::byte> reyesDiceQueue;          // Reyes dice queue entries, for patch keys
		std::uint32_t reyesPatchIndexBase = kCLodDiagnosticInvalid;  // key clusters at or above this are dice queue entries
		std::span<const std::byte> groups;                  // cluster groups (GPU copy: firstGroupVertex carries the part index)
		std::span<const std::byte> meshMetadata;            // per-mesh metadata rows
		std::span<const std::byte> clodOffsets;             // per-draw CLod offsets rows
		std::span<const std::byte> materialRecords;         // host material records by slot (palette rows among them)
	};

	// What a visibility key names, decoded as the resolve shaders decode it.
	struct CLodVisKeyDescription {
		bool hit = false;    // false for a cleared key
		std::string error;   // why the decode stopped early, when it did (empty when it reached the cluster)

		float depth = 0.0f;
		std::uint32_t keyCluster = 0;   // as written: a visible cluster, or a Reyes patch index above the base
		std::uint32_t keyTriangle = 0;  // triangle, or micro-triangle of a patch
		bool reyesPatch = false;
		std::uint32_t reyesPatchIndex = kCLodDiagnosticInvalid;
		std::uint32_t reyesDiceMaterialIndex = kCLodDiagnosticInvalid;
		std::uint32_t reyesDiceFlags = 0;

		std::uint32_t visibleCluster = kCLodDiagnosticInvalid;
		std::uint32_t triangle = 0;
		bool voxel = false;
		std::uint32_t drawRecord = kCLodDiagnosticInvalid;  // the host's draw record (instance) the cluster was drawn for
		std::uint32_t localMeshlet = 0;
		std::uint32_t globalGroup = kCLodDiagnosticInvalid;
		bool hasSideBand = false;
		std::uint32_t assemblyTransform = kCLodDiagnosticInvalid;  // side band .x
		std::uint32_t sideBandPaletteIndex = kCLodDiagnosticInvalid;  // side band .y
	};
	CLodVisKeyDescription DescribeCLodVisKey(std::uint64_t key, const CLodVisKeyTables& tables);

	// The meshes behind a cluster: the draw's (through its CLod offsets row) and the part owning the cluster's group (the same
	// unless an assembly portal reached it). Fields stay invalid / zero for rows the tables lack.
	struct CLodClusterMeshDescription {
		std::uint32_t drawMetadata = kCLodDiagnosticInvalid;
		std::uint64_t drawMeshIdentity = 0;
		std::uint32_t drawMaterialSlotCount = 0;
		std::uint32_t partMetadata = kCLodDiagnosticInvalid;
		std::uint64_t partMeshIdentity = 0;
		std::uint32_t partMaterialSlotCount = 0;
		std::uint32_t partVertexFlags = 0;
	};
	CLodClusterMeshDescription DescribeCLodClusterMeshes(std::uint32_t clodOffsetIndex, std::uint32_t globalGroup, const CLodVisKeyTables& tables);

	struct CLodPaletteEntryDescription {
		std::uint32_t materialDataIndex = 0;
		std::uint32_t materialEvalCompileFlagsID = 0;
		std::uint32_t materialReyesEvalCompileFlagsID = 0;
		std::uint32_t rasterBucketIndex = 0;
	};

	// The material the resolve picks: a palette only when it has more than one row, the side band's index clamped to it;
	// otherwise (or when the row is missing) `drawMaterialDataIndex`, the draw mesh's own material.
	struct CLodMaterialResolveDescription {
		std::uint32_t paletteIndexUsed = 0;
		std::uint32_t resolvedMaterialDataIndex = kCLodDiagnosticInvalid;
		std::vector<CLodPaletteEntryDescription> palette;  // the rows read, from paletteBase on
	};
	CLodMaterialResolveDescription DescribeCLodMaterialResolve(std::uint32_t paletteBase, std::uint32_t paletteCount,
		std::uint32_t drawMaterialDataIndex, const CLodVisKeyDescription& key, const CLodVisKeyTables& tables);

	// CLod's debug panels, registered with the debug panel service CLod uses (br::render::CLodDebugPanelService: the module
	// host's, or CLod's own without one). A host opens a container titled with the panel's name and calls its draw inside, on
	// its UI thread between ImGui's NewFrame and Render. BasicRenderer's menu draws each where it always sat:
	inline constexpr std::string_view kCLodTelemetryPanelName = "CLod Work Graph Telemetry";        // its own window
	inline constexpr std::string_view kCLodCullingPanelName = "CLod Culling and Streaming";         // inside "Geometry and Culling"
	inline constexpr std::string_view kCLodRasterizationPanelName = "CLod Rasterization and Reyes"; // a collapsing section
	inline constexpr std::string_view kCLodVirtualShadowsPanelName = "Virtual Shadows";             // a collapsing section

	// Registers the panels with the service CLod uses now, unless they already are (again after the host changed). Any
	// thread. The panels' state is process-wide: it outlives graphs, extensions and registrations.
	void EnsureCLodDebugPanelsRegistered();
	// Draws CLod's panel of that name inside the caller's open container, through the panel service (br::render::
	// CLodDrawDebugPanels). False when it drew nothing: no such panel, or a host that draws its panels itself. UI thread.
	bool DrawCLodDebugPanel(std::string_view name);
	// Whether the telemetry panel waits for a work graph telemetry capture (which needs CLod's telemetry requested).
	bool IsCLodDebugCapturePending();
	// Whether a render graph exists: the telemetry panel offers captures only then. The menu reports it as it sets its graph.
	void SetCLodDebugPanelGraphAvailable(bool available);
	// Drops the panels' setting subscriptions and buffer lookups (before the renderer that holds CLod's directory goes). A
	// later draw starts them again.
	void ResetCLodDebugPanels();

} // namespace clod
