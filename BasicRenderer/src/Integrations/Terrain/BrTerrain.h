#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include <ORGTerrainRVT/Terrain.h>


namespace org::materials::graph { struct MaterialGraph; }
namespace org { class IRenderGraphExtension; class RenderGraph; class RenderPassBuilder; using PassBuilder = RenderPassBuilder; }
struct UpdateContext;

// BasicRenderer's use of the terrain module (Plugins/Terrain): the layered terrain material and its runtime virtual texture.
// BasicRenderer publishes the material rows (TerrainManager, under org::terrain::res names), implements terrain.textures over its
// texture streaming (shaders/host/terrain/terrain_textures.hlsli), makes each frame's org::terrain::Frame (the primary camera and the terrain settings), and its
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

	// The module's frame (org::terrain::Frame) from an UpdateContext and the terrain settings: the primary camera, the switches, the
	// RVT's per-frame settings and the published terrain's generation. Made once per frame by MakeBrModuleFrames.
	std::shared_ptr<const org::terrain::Frame> MakeBrTerrainFrame(const UpdateContext& update);

	// The RVT's settings now (terrainRvt*), clamped for this device.
	org::terrain::RvtConfig BrTerrainRvtConfig();

	// Render thread, before a build: the frame buffer, and with rvt the RVT's resources for the settings' shape.
	void EnsureBrTerrainPersistent(org::terrain::Persistent& persistent, bool rvt);

	// The frame's upload and, with rvt, the RVT's passes at insertPoint: after material binning and before the first pass that
	// samples the terrain (RendererGraphConstruction computes it from the recipe).
	std::unique_ptr<org::IRenderGraphExtension> MakeBrTerrainExtension(std::shared_ptr<const org::terrain::Persistent> persistent, bool rvt,
		org::ExternalInsertPoint insertPoint);

	// What BasicRenderer's terrain.textures reads and writes: the per-frame constants, the streaming metadata and the streaming
	// feedback.
	void DeclareBrTerrainTextures(org::PassBuilder& builder);

	// The terrain module's provider library (OP8.2; Plugins/Terrain/shaders/terrain_providers.mtlx, staged in TerrainShaders/):
	// registered once, with TerrainHost/ as the root its files resolve under (shaders/host/terrain/terrain_material_nodes.hlsli),
	// and its resource set terrain.sampling mapped to org::terrain::SamplingInterfaceResources(true) (BrProviderResources.h). Called
	// by EnsureBrMaterialProviders, before anything compiles.
	void RegisterBrTerrainProviders();

	// The terrain's material (OP9.4; Plugins/Terrain/shaders/terrain_material.mtlx, "Terrain as a graph" in the module's README):
	// the module's document, loaded over the materials module's staged MaterialX libraries and the module's own libraries
	// (terrain_providers.mtlx, terrain_land.mtlx), in two forms, TerrainMaterialForm: CustomNode (M_terrain, the
	// module's evaluation behind custom nodes) or Land (M_terrain_land, the layers folded over the record list terrain.layers).
	// The form a run uses is BR_TERRAIN_FORM (custom, the default, or land), read once.
	// (br::materials names it too, for BuildTerrainMaterialGraph; it lives here so this header need not declare that namespace.)
	enum class TerrainMaterialForm : uint8_t { CustomNode, Land };
	TerrainMaterialForm BrTerrainMaterialFormInUse();
	const char* BrTerrainMaterialFormName(TerrainMaterialForm form);
	// Where the document and the libraries are read from: by default the staged folders (MaterialsShaders/mtlx/, TerrainShaders/).
	// A test sets its source trees before the first load.
	struct BrTerrainMaterialSources {
		std::filesystem::path mtlxLibraries, orgmlib, terrainShaders;
	};
	void SetBrTerrainMaterialSources(BrTerrainMaterialSources sources);
	// The folders in use (the staged ones unless a test set its own): every document the renderer loads reads its libraries from
	// them (MaterialDescriptionGraph.h LoadMaterialDocument, OP9.6).
	BrTerrainMaterialSources BrTerrainMaterialSourcesInUse();
	// The module's libraries a document using the terrain's nodes loads over (terrain_providers.mtlx, terrain_land.mtlx).
	std::vector<std::filesystem::path> BrTerrainMaterialLibraries();
	// A form's graph as the document has it (its constants at their defaults), loaded once. Throws with the loader's diagnostics
	// when the document does not load or the build has no MaterialX.
	std::shared_ptr<const org::materials::graph::MaterialGraph> BrTerrainMaterialGraph(TerrainMaterialForm form);

	// The RVT's host bake for the graph form (org::terrain::Options::rvtBake; shaders/host/terrain/terrain_rvt_bake.hlsli): the form's
	// program, compiled for the bake row (terrain set 0, the geometric displacement's sample flags), inline. Disabled for the
	// custom form, with BR_TERRAIN_HOST_BAKE=0, or with an error logged when the program does not compile (the module's own bake
	// then).
	org::terrain::Options::HostBake BrTerrainRvtBake();
	// The land form's host bake whatever form the run uses, made once (null when its program does not compile): what
	// BrTerrainRvtBake returns under the land form, and what the preprocess compiles the bake variant with.
	std::optional<org::terrain::Options::HostBake> BrTerrainLandRvtBake();

} // namespace br::render
