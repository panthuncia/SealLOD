#include "BasicRenderer/Extensions/VirtualGeometry/CLodDiagnostics.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

#include <flecs.h>

#include <BasicRenderer/Assets/ClusterLODShaderTypes.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodTelemetry.h>
#include <BasicRenderer/Extensions/ResourceComponent.h>
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h>

#include "Scene/ECS/RendererECSManager.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionComponents.h"

// CLod publishes its diagnostic buffers in the renderer's ECS directory (PublishCLodResource: Components::Resource, the
// buffer's tag and the variant's type tag). The lookups here are the queries the renderer's diagnostics made themselves.
namespace clod {

	namespace {

		using ResourceQuery = flecs::query<const Components::Resource>;

		flecs::entity VariantEntity(flecs::world& world, CLodDiagnosticVariant variant) {
			switch (variant) {
			case CLodDiagnosticVariant::VisibilityBuffer: return world.component<CLodExtensionVisibilityBufferTag>();
			case CLodDiagnosticVariant::AlphaBlend: return world.component<CLodExtensionAlphaBlendTag>();
			case CLodDiagnosticVariant::Shadow: return world.component<CLodExtensionShadowTag>();
			case CLodDiagnosticVariant::RayTracing: return world.component<CLodExtensionRayTracingTag>();
			}
			return world.component<CLodExtensionVisibilityBufferTag>();
		}

		template<class Tag>
		ResourceQuery BuildQuery(flecs::world& world, flecs::entity variantEntity) {
			return world.query_builder<const Components::Resource>()
				.template with<Tag>()
				.template with<CLodExtensionTypeTag>(variantEntity)
				.build();
		}

		ResourceQuery BuildResourceQuery(CLodDiagnosticVariant variant, CLodDiagnosticBuffer buffer) {
			auto& world = RendererECSManager::GetInstance().GetWorld();
			const auto variantEntity = VariantEntity(world, variant);
			switch (buffer) {
			case CLodDiagnosticBuffer::WorkGraphTelemetry: return BuildQuery<CLodWorkGraphTelemetryBufferTag>(world, variantEntity);
			case CLodDiagnosticBuffer::VisibleClusters: return BuildQuery<VisibleClustersBufferTag>(world, variantEntity);
			case CLodDiagnosticBuffer::VisibleClustersCounter: return BuildQuery<VisibleClustersCounterTag>(world, variantEntity);
			case CLodDiagnosticBuffer::Phase1RasterIndirectArgs: return BuildQuery<CLodPrimaryPhase1RasterIndirectArgsTag>(world, variantEntity);
			case CLodDiagnosticBuffer::Phase1RasterHistogram: return BuildQuery<CLodPrimaryPhase1RasterHistogramTag>(world, variantEntity);
			case CLodDiagnosticBuffer::Phase1SwRasterHistogram: return BuildQuery<CLodPrimaryPhase1SwRasterHistogramTag>(world, variantEntity);
			case CLodDiagnosticBuffer::Phase1SwRasterIndirectArgs: return BuildQuery<CLodPrimaryPhase1SwRasterIndirectArgsTag>(world, variantEntity);
			case CLodDiagnosticBuffer::Phase1SwVisibleClustersCounter:
				return BuildQuery<CLodPrimaryPhase1SwVisibleClustersCounterTag>(world, variantEntity);
			case CLodDiagnosticBuffer::OcclusionReplayState: return BuildQuery<CLodOcclusionReplayStateBufferTag>(world, variantEntity);
			case CLodDiagnosticBuffer::ReyesTelemetryPhase1: return BuildQuery<CLodReyesTelemetryBufferPhase1Tag>(world, variantEntity);
			case CLodDiagnosticBuffer::ReyesTelemetryPhase2: return BuildQuery<CLodReyesTelemetryBufferPhase2Tag>(world, variantEntity);
			case CLodDiagnosticBuffer::DeepVisibilityCounter: return BuildQuery<CLodDeepVisibilityCounterTag>(world, variantEntity);
			case CLodDiagnosticBuffer::DeepVisibilityOverflowCounter: return BuildQuery<CLodDeepVisibilityOverflowCounterTag>(world, variantEntity);
			case CLodDiagnosticBuffer::DeepVisibilityStats: return BuildQuery<CLodDeepVisibilityStatsTag>(world, variantEntity);
			case CLodDiagnosticBuffer::VirtualShadowStats: return BuildQuery<CLodVirtualShadowStatsTag>(world, variantEntity);
			case CLodDiagnosticBuffer::VirtualShadowRuntimeState: return BuildQuery<CLodVirtualShadowRuntimeStateTag>(world, variantEntity);
			}
			return BuildQuery<CLodWorkGraphTelemetryBufferTag>(world, variantEntity);
		}

		// The first matching entity whose resource is still alive.
		std::shared_ptr<org::Resource> FirstAlive(ResourceQuery& query) {
			std::shared_ptr<org::Resource> found;
			query.each([&](const Components::Resource& component) {
				if (!found) {
					found = component.resource.lock();
				}
			});
			return found;
		}

		template<class T>
		bool Row(std::span<const std::byte> table, std::size_t index, T& out) {
			if ((index + 1u) * sizeof(T) > table.size()) {
				return false;
			}
			std::memcpy(&out, table.data() + index * sizeof(T), sizeof(T));
			return true;
		}

		// visibilityPacking.hlsli: 31 depth bits, 26 cluster bits, 7 triangle bits.
		constexpr std::uint32_t kTriangleBits = 7u, kClusterBits = 26u;
		constexpr std::uint32_t kVoxelFlag = 0x80000000u;

	} // namespace

	std::shared_ptr<org::Resource> FindCLodDiagnosticBuffer(CLodDiagnosticVariant variant, CLodDiagnosticBuffer buffer) {
		auto query = BuildResourceQuery(variant, buffer);
		return FirstAlive(query);
	}

	std::uint32_t FindCLodVisibleClusterCapacity(CLodDiagnosticVariant variant) {
		auto& world = RendererECSManager::GetInstance().GetWorld();
		std::uint32_t visibleClusterCapacity = 0u;
		world.query_builder<const CLodVisibleClusterCapacity>()
			.with<VisibleClustersBufferTag>()
			.with<CLodExtensionTypeTag>(VariantEntity(world, variant))
			.build()
			.each([&](const CLodVisibleClusterCapacity& capacity) {
				visibleClusterCapacity = capacity.maxVisibleClusters;
			});
		return visibleClusterCapacity;
	}

	struct CLodDiagnosticBufferLookup::Query {
		ResourceQuery query;
	};

	CLodDiagnosticBufferLookup::CLodDiagnosticBufferLookup() = default;

	CLodDiagnosticBufferLookup::CLodDiagnosticBufferLookup(CLodDiagnosticVariant variant, CLodDiagnosticBuffer buffer)
		: m_query(std::make_unique<Query>(Query{ BuildResourceQuery(variant, buffer) })) {
	}

	CLodDiagnosticBufferLookup::~CLodDiagnosticBufferLookup() = default;
	CLodDiagnosticBufferLookup::CLodDiagnosticBufferLookup(CLodDiagnosticBufferLookup&& other) noexcept = default;
	CLodDiagnosticBufferLookup& CLodDiagnosticBufferLookup::operator=(CLodDiagnosticBufferLookup&& other) noexcept = default;

	std::shared_ptr<org::Resource> CLodDiagnosticBufferLookup::Find() const {
		if (!m_query) return {};
		return FirstAlive(m_query->query);
	}

	static_assert(static_cast<std::uint32_t>(CLodTelemetryRequester::Menu) == static_cast<std::uint32_t>(CLodWorkGraphTelemetryRequester::Menu));
	static_assert(static_cast<std::uint32_t>(CLodTelemetryRequester::VisibilityDebug) ==
		static_cast<std::uint32_t>(CLodWorkGraphTelemetryRequester::VisibilityDebug));
	static_assert(static_cast<std::uint32_t>(CLodTelemetryRequester::VirtualShadowDebug) ==
		static_cast<std::uint32_t>(CLodWorkGraphTelemetryRequester::VirtualShadowDebug));

	void SetCLodTelemetryRequested(CLodTelemetryRequester requester, bool requested) {
		SetCLodWorkGraphTelemetryRequested(static_cast<CLodWorkGraphTelemetryRequester>(requester), requested);
	}

	bool IsCLodTelemetryRequested() {
		return IsCLodWorkGraphTelemetryEnabled();
	}

	CLodVisKeyDescription DescribeCLodVisKey(std::uint64_t key, const CLodVisKeyTables& tables) {
		CLodVisKeyDescription description;
		if (key == ~std::uint64_t{ 0 }) {
			description.error = "no geometry (cleared visibility key)";
			return description;
		}
		description.hit = true;
		description.keyTriangle = static_cast<std::uint32_t>(key & ((1u << kTriangleBits) - 1u));
		description.keyCluster = static_cast<std::uint32_t>((key >> kTriangleBits) & ((1u << kClusterBits) - 1u));
		const std::uint32_t depthBits = static_cast<std::uint32_t>(key >> (kTriangleBits + kClusterBits)) << 1u;
		std::memcpy(&description.depth, &depthBits, sizeof(description.depth));

		description.visibleCluster = description.keyCluster;
		description.triangle = description.keyTriangle;
		if (description.keyCluster >= tables.reyesPatchIndexBase) {
			description.reyesPatch = true;
			description.reyesPatchIndex = description.keyCluster - tables.reyesPatchIndexBase;
			CLodReyesDiceQueueEntry dice{};
			if (!Row(tables.reyesDiceQueue, description.reyesPatchIndex, dice)) {
				description.error = "Reyes patch key outside the read dice queue";
				return description;
			}
			description.visibleCluster = dice.visibleClusterIndex;
			description.triangle = dice.sourcePrimitiveAndSplitConfig & 0xFFFFu;
			description.reyesDiceMaterialIndex = dice.materialIndex;
			description.reyesDiceFlags = dice.flags;
		}

		std::array<std::uint32_t, 4> cluster{};
		if (!Row(tables.visibleClusters, description.visibleCluster, cluster)) {
			description.error = "visible cluster outside the read buffer";
			return description;
		}
		description.drawRecord = cluster[0] >> PackedVisibleClusterViewBits;
		description.localMeshlet = cluster[1] & 0x3FFFu;
		description.globalGroup = ((cluster[1] >> 14u) & 0x3FFFFu) | ((cluster[2] & 0x3u) << 18u) | (((cluster[3] >> 30u) & 0x1u) << 20u);
		description.voxel = (cluster[3] & kVoxelFlag) != 0u;

		std::array<std::uint32_t, 2> sideBand{};
		if (Row(tables.visibleClusterSideBand, description.visibleCluster, sideBand)) {
			description.hasSideBand = true;
			description.assemblyTransform = sideBand[0];
			description.sideBandPaletteIndex = sideBand[1];
		}
		return description;
	}

	CLodClusterMeshDescription DescribeCLodClusterMeshes(std::uint32_t clodOffsetIndex, std::uint32_t globalGroup, const CLodVisKeyTables& tables) {
		CLodClusterMeshDescription description;
		MeshInstanceClodOffsets offsets{};
		CLodMeshMetadata metadata{};
		if (Row(tables.clodOffsets, clodOffsetIndex, offsets) && Row(tables.meshMetadata, offsets.clodMeshMetadataIndex, metadata)) {
			description.drawMetadata = offsets.clodMeshMetadataIndex;
			description.drawMeshIdentity = (static_cast<std::uint64_t>(metadata.meshIdentityHi) << 32u) | metadata.meshIdentityLo;
			description.drawMaterialSlotCount = metadata.materialSlotCount;
		}
		// GPU copy of the group: the CPU's firstGroupVertex field carries partIndex, the metadata row of the owning part.
		ClusterLODGroup group{};
		CLodMeshMetadata partMetadata{};
		if (Row(tables.groups, globalGroup, group) && Row(tables.meshMetadata, group.firstGroupVertex, partMetadata)) {
			description.partMetadata = group.firstGroupVertex;
			description.partMeshIdentity = (static_cast<std::uint64_t>(partMetadata.meshIdentityHi) << 32u) | partMetadata.meshIdentityLo;
			description.partMaterialSlotCount = partMetadata.materialSlotCount;
			description.partPerMesh = partMetadata.perMeshBufferIndex;
		}
		return description;
	}

	CLodMaterialResolveDescription DescribeCLodMaterialResolve(std::uint32_t paletteBase, std::uint32_t paletteCount,
		std::uint32_t drawMaterialDataIndex, const CLodVisKeyDescription& key, const CLodVisKeyTables& tables) {
		// CLodResolveMaterial: a palette only when it has more than one row; the side band's index, clamped.
		CLodMaterialResolveDescription description;
		description.resolvedMaterialDataIndex = drawMaterialDataIndex;
		if (paletteCount > 1u) {
			for (std::uint32_t slot = 0; slot < paletteCount; ++slot) {
				CLodMaterialPaletteEntry entry{};
				if (!Row(tables.materialPalettes, paletteBase + slot, entry)) {
					break;
				}
				description.palette.push_back(
					{ entry.materialDataIndex, entry.materialEvalCompileFlagsID, entry.materialReyesEvalCompileFlagsID, entry.rasterBucketIndex });
			}
			const std::uint32_t requested = key.hasSideBand ? key.sideBandPaletteIndex : 0u;
			description.paletteIndexUsed = (std::min)(requested, paletteCount - 1u);
			if (description.paletteIndexUsed < description.palette.size()) {
				description.resolvedMaterialDataIndex = description.palette[description.paletteIndexUsed].materialDataIndex;
			}
		}
		return description;
	}

} // namespace clod
