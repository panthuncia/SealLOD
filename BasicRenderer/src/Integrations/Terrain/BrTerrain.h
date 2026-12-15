#pragma once

#include <cstdint>
#include <memory>

#include <Terrain/Terrain.h>

namespace org { class IRenderGraphExtension; class RenderGraph; class RenderPassBuilder; using PassBuilder = RenderPassBuilder; }
struct UpdateContext;

// BasicRenderer's use of the terrain module (Plugins/Terrain): the layered terrain material and its runtime virtual texture.
// BasicRenderer publishes the material rows (TerrainManager, under terrain::res names), implements terrain.textures over its
// texture streaming (shaders/host/terrain/terrain_textures.hlsli), makes each frame's terrain::Frame (the primary camera and the terrain settings), and its
// terrain program's nodes call terrain.sample (shaders/host/terrain/terrain_material_nodes.hlsli): the terrain keeps its own
// surface and the program's surface node turns it into a closure, in every pass a program runs in (OP7.3).
namespace br::render {

	// A Reyes patch of the terrain shades with its micro-triangle's normal blended with the terrain's normal at a coarser mip
	// (TerrainHost/terrain_material_nodes.hlsli): the blend (0 to 1) and the mip bias (0 to kTerrainReyesNormalMipBiasMax).
	inline constexpr const char* kTerrainReyesNormalBlendSettingName = "terrainReyesNormalBlend";
	inline constexpr const char* kTerrainReyesNormalMipBiasSettingName = "terrainReyesNormalMipBias";
	inline constexpr float kTerrainReyesNormalBlendDefault = 0.35f;
	inline constexpr uint32_t kTerrainReyesNormalMipBiasDefault = 2u;
	inline constexpr uint32_t kTerrainReyesNormalMipBiasMax = 8u;
	// The settings now, clamped.
	float BrTerrainReyesNormalBlend();
	uint32_t BrTerrainReyesNormalMipBias();

	// The terrain overlay source (OP7.4; MaterialsHost/terrain_overlay_source.hlsli): "terrain", a Field source composing the
	// terrain's surface over the programs of the objects that opt in (Renderer::SetInstanceMaterialOverlay) with the MixOver
	// operator. Registered once per process at renderer start; BR_TERRAIN_OVERLAY_SOURCE=0 leaves it out (the gate's cost case
	// with no source). Registering it costs nothing until an object opts in (compose variants, BrMaterialPrograms.h).
	inline constexpr const char* kTerrainOverlaySourceName = "terrain";
	void RegisterBrTerrainOverlaySource();

	// The module's frame (terrain::Frame) from an UpdateContext and the terrain settings: the primary camera, the switches, the
	// RVT's per-frame settings and the published terrain's generation. Made once per frame by MakeBrModuleFrames.
	std::shared_ptr<const terrain::Frame> MakeBrTerrainFrame(const UpdateContext& update);

	// The RVT's settings now (terrainRvt*), clamped for this device.
	terrain::RvtConfig BrTerrainRvtConfig();

	// Render thread, before a build: the frame buffer, and with rvt the RVT's resources for the settings' shape.
	void EnsureBrTerrainPersistent(terrain::Persistent& persistent, bool rvt);

	// The frame's upload and, with rvt, the RVT's passes at insertPoint: after material binning and before the first pass that
	// samples the terrain (RendererGraphConstruction computes it from the recipe).
	std::unique_ptr<org::IRenderGraphExtension> MakeBrTerrainExtension(std::shared_ptr<const terrain::Persistent> persistent, bool rvt,
		org::ExternalInsertPoint insertPoint);

	// What BasicRenderer's terrain.textures reads and writes: the per-frame constants, the streaming metadata and the streaming
	// feedback.
	void DeclareBrTerrainTextures(org::PassBuilder& builder);

	// The terrain module's provider library (OP8.2; Plugins/Terrain/shaders/terrain_providers.mtlx, staged in TerrainShaders/):
	// registered once, with TerrainHost/ as the root its files resolve under (shaders/host/terrain/terrain_material_nodes.hlsli),
	// and its resource set terrain.sampling mapped to terrain::SamplingInterfaceResources(true) (BrProviderResources.h). Called
	// by EnsureBrMaterialProviders, before anything compiles.
	void RegisterBrTerrainProviders();

} // namespace br::render
