#pragma once

#include <memory>

#include <Terrain/Terrain.h>

namespace org { class IRenderGraphExtension; class RenderGraph; class RenderPassBuilder; using PassBuilder = RenderPassBuilder; }
struct UpdateContext;

// BasicRenderer's use of the terrain module (Plugins/Terrain): the layered terrain material and its runtime virtual texture.
// BasicRenderer publishes the material rows (TerrainManager, under terrain::res names), implements terrain.textures over its
// texture streaming (shaders/host/terrain/terrain_textures.hlsli), makes each frame's terrain::Frame (the primary camera and the terrain settings), and its
// material evaluation, path tracer and reflections call terrain.sample (shaders/Include/materials/terrainMaterial.hlsli). The
// terrain keeps its own surface, never MaterialInputs; evaluation writes it through the surface encoder (terrainSurfaceWrite.hlsli).
namespace br::render {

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

	// On a BasicRenderer pass whose shaders sample the terrain: terrain::DeclareSampling (the material passes declare the texture
	// interface's resources themselves, as they always read them).
	void DeclareBrTerrainSampling(org::PassBuilder& builder, bool rvt);

} // namespace br::render
