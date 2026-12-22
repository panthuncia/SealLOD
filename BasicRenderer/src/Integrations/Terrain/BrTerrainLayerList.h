#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include <ORGTerrainRVT/TerrainGpuTypes.h>

#include "Render/RenderGraph/RenderGraphExtension.h"

// The terrain module's record list terrain.layers (Plugins/Terrain/shaders/terrain_providers.mtlx; README.md "Terrain as a
// graph"), which the terrain's graph form folds over (terrain_land.mtlx): BasicRenderer produces it for the active terrain set.
// A cell per region of the set's region grid (world-planar over terrain XY), a record per layer of the region in slot order:
// slot, the layer's row, its TERRAIN_LAYER_FLAG_* and its UV scale. TerrainManager publishes the active set's rows here
// (PublishBrTerrainLayerList, from its CPU copies: none of the record's fields is a descriptor, so the GPU rows' descriptor
// patching does not reach them); an upload pass writes them, and the exports TerrainLayers::Records and TerrainLayers::State
// serve them under the resource set terrain.layers.
namespace br::render {

	// The list's capacity in 16-byte rows (headers and records). A set that needs more publishes the list unavailable (an error
	// is logged): the graph form's folds then see no layer.
	inline constexpr uint32_t kTerrainLayerListCapacityRows = 1u << 18;

	// Owner thread: the active set's rows (empty spans and a default set: no terrain, the list unavailable).
	void PublishBrTerrainLayerList(const org::terrain::gpu::TerrainSetInfo& set, std::span<const org::terrain::gpu::TerrainRegionInfo> regions,
		std::span<const org::terrain::gpu::TerrainLayerRefInfo> layerRefs, std::span<const org::terrain::gpu::TerrainLayerInfo> layers);

	// The resource set terrain.layers (the two exports), for the provider registry. Before the provider library registers.
	void RegisterBrTerrainLayerListResources();

	// The upload pass at insertPoint (pass) and the exports (exports): two extensions, as the exports serve every epoch.
	std::unique_ptr<org::IRenderGraphExtension> MakeBrTerrainLayerListExtension(bool pass, bool exports, org::ExternalInsertPoint insertPoint);

	struct BrTerrainLayerListStatus {
		bool available = false;
		uint32_t cells = 0, records = 0, maxRecordsPerCell = 0;
		uint64_t publications = 0, uploads = 0;
	};
	BrTerrainLayerListStatus BrTerrainLayerListState();

} // namespace br::render
