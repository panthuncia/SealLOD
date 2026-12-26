#pragma once

// Converts a MaterialDescription to a material graph: one call of the material library's orgm_openpbr_surface
// (docs/material/Materials_Cutover.md stage 1, decision C1; ORGMaterials/Graph/MaterialLibrary.h). It reads the description the way
// the old SlabGraph lowering (deleted in stage 14e) did, so the two agreed on every closure parameter, weight and coverage,
// with the differences Materials_Cutover.md §5 lists (vertex colour, normal scale, occlusion strength, the base colour alpha
// channel).
//
// Features the library does not express yet are gaps: such a description keeps the old path until the stage that covers it
// (decision C4). Textures are named by file: the asset's path, else the description's source path, else the asset's address.

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <ORGMaterials/Graph/MaterialGraph.h>
#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <ORGMaterials/Skyrim/SkyrimMaterial.h>

struct MaterialDescription;
struct MaterialGraphSource;
class TextureAsset;
namespace br::render { enum class TerrainMaterialForm : uint8_t; }

namespace br::materials {

	// DescriptionGraphGap: no description is a gap since OP7.2, so the namespace holds no bits. Retired: 1u << 0 Height (Reyes
	// displacement, covered since stage 4c, as parallax since 4b); 1u << 1 ObjectTriplanar (covered since stage 4d, orgmlib
	// orgm_object_triplanar); 1u << 2 ExtensionKind and 1u << 4 AdditionalTextures (approximations since stage 14a, below); 1u << 3
	// Terrain (the terrain program since OP7.2, BuildTerrainMaterialGraph); 1u << 5 GlintFootprint (covered since stage 4g,
	// orgm_slab glint_texcoord). MaterialDescriptionGraph::gaps stays for a future gap.

	// What a covered description binds without (stage 14a): the program is the description less the feature, counted and
	// logged. No content had either at 4f (0 rows), and the old path that kept them goes in 14b.
	namespace DescriptionGraphApproximation {
		enum : uint32_t {
			KindAsBase = 1u << 0,          // a registered closure kind its schema cannot state as the fixed path writes it (stage 4e):
			                               // the base renders as its Slab, as an unknown kind does
			AdditionalTexturesIgnored = 1u << 1, // extra texture roles the library has no slot for (no importer fills them)
			OpticalInputsIgnored = 1u << 2, // OpenPBR inputs the USD importer records and the description path does not lower (D131,
			                               // OP10.1): over a registered kind's base, or without their extension registered.
		};
	}

	// BasicRenderer's host-named parallax inputs (ContentProgramProviders, materials_program_host.hlsli): the scale folds
	// parallax on/off, the object parallax height scale and the height fade at the sample's distance; the fade sets the march's
	// step cap, as the fixed path does.
	inline constexpr const char* kParallaxScaleInput = org::materials::graph::library::kParallaxScaleInput;
	inline constexpr const char* kParallaxFadeInput = org::materials::graph::library::kParallaxFadeInput;
	// Its displacement scales, renderer settings the frame constants carry: the object scale (objectReyesDisplacementScale),
	// which a description's displacement is multiplied by, and the terrain's (terrainReyesDisplacementGlobalScale), which the
	// terrain module's document reads (terrain_material.mtlx). A document's own displacement is in scene units and reads neither.
	inline constexpr const char* kDisplacementScaleInput = org::materials::graph::library::kDisplacementScaleInput;
	inline constexpr const char* kTerrainDisplacementScaleInput = "terrain.displacement_scale";

	// The terrain program's custom nodes (Materials_Overhaul_Plan.md OP7.2, OD28): the terrain module declares them
	// (terrain_providers.mtlx) and BasicRenderer implements them (TerrainHost/terrain_material_nodes.hlsli). Each takes the world
	// position with its gradients (passthrough), the shading normal, vertex colour 0, the terrain set and the sample flags.
	inline constexpr const char* kTerrainSurfaceNode = "ND_terrain_surface";     // surface, one Slab with a glint
	inline constexpr const char* kTerrainHeightNode = "ND_terrain_height";       // float, blend.height
	inline constexpr const char* kTerrainOcclusionNode = "ND_terrain_occlusion"; // float, orgm_material's occlusion
	// TerrainEvaluateSurface's sample flags (TerrainShaders/include/terrain.hlsli TERRAIN_SAMPLE_*).
	inline constexpr uint32_t kTerrainSampleGeometricDisplacement = 1u << 0;

	// A terrain row's instance values: its terrain set (Material::SetTerrainSetIndex), its sample flags (geometric displacement
	// when the material has MATERIAL_GEOMETRIC_DISPLACEMENT) and the range its geometric displacement maps the terrain's height
	// onto (object units along the normal; both 0 for a row that does not displace). They are instance constants, not program
	// identity: every terrain row binds the one terrain program.
	struct TerrainGraphArguments {
		uint32_t terrainSet = 0;
		uint32_t sampleFlags = 0;
		float displacementMin = 0.0f;
		float displacementMax = 0.0f;
	};

	// The terrain material's two forms (OP9.4; the terrain module's terrain_material.mtlx): CustomNode (M_terrain: orgm_material's
	// surface is terrain_surface, its occlusion terrain_occlusion) and Land (M_terrain_land: the layers folded over the record list
	// terrain.layers, terrain_land.mtlx). In both, blend.height is terrain_height and the displacement is the height mapped onto the
	// row's displacement range (mix(displacement_min, displacement_max, clamp(terrain_height, 0, 1))): Reyes patches displace
	// through the program's displacement slice, as any displacing program's (OP7.3). Opaque, one-sided.
	using br::render::TerrainMaterialForm; // BrTerrain.h: CustomNode, Land

	// The terrain program's graph in a form (default: the run's, BrTerrainMaterialFormInUse): the module's document (BrTerrain.h
	// BrTerrainMaterialGraph) with the row's instance values set on its constant nodes (terrain_set, sample_flags,
	// displacement_min, displacement_max; org::terrain::kMaterialConstants). Throws when the document does not load.
	org::materials::graph::MaterialGraph BuildTerrainMaterialGraph(const TerrainGraphArguments& terrain);
	org::materials::graph::MaterialGraph BuildTerrainMaterialGraph(const TerrainGraphArguments& terrain, TerrainMaterialForm form);

	struct MaterialDescriptionGraph {
		org::materials::graph::MaterialGraph graph;
		org::materials::graph::library::OpenPBRSurfaceArguments arguments; // what the graph was built from (defaults for terrain)
		bool terrain = false; // the terrain program's graph (a SarpTerrain description; BuildTerrainMaterialGraph)
		std::string error;    // a terrain description whose document did not load (gaps holds no bit for it: the row binds its proxy)
		uint32_t gaps = 0;                                     // DescriptionGraphGap bits
		uint32_t approximations = 0;                           // DescriptionGraphApproximation bits
		std::map<std::string, std::shared_ptr<TextureAsset>> textures; // the graph's file names; null for a source path only
		bool Covered() const { return gaps == 0; }
	};

	// A SarpTerrain description converts to the terrain graph with `terrain`'s instance values; any other to orgm_openpbr_surface.
	MaterialDescriptionGraph BuildMaterialDescriptionGraph(const MaterialDescription& description, const TerrainGraphArguments& terrain = {});

	// A graph source (OP9.5: a glTF material, Material::CreateFromGraphSource) converts to the library's glTF graph
	// (BuildGltfMaterial). Each texture slot's key resolves to its asset, which names the texture as a description's slot does
	// (the asset's file, else its address; a second asset of one file gets a number) in the asset's colour space; a key with no asset
	// is an absent texture. `arguments` is
	// the material's proxy arguments (GltfProxyArguments).
	// A network source (OP9.6, a UsdShade network read by the USD importer) builds org::materials::graph::BuildSurfaceNetwork's graph, each
	// image's file renamed to its asset's (as a glTF slot is), its colour space the asset's; a document source builds the material
	// LoadMaterialDocument loads. Either takes its two-sidedness and its proxy arguments from the row's description
	// (MaterialGraphSource::row); a network the walker refuses, or a document that does not load, leaves `error` set and the graph
	// empty (the row binds its proxy).
	MaterialDescriptionGraph BuildMaterialGraphSourceGraph(const MaterialGraphSource& source);

	// A MaterialX document's material (OP9.6, a USD shader's sourceAsset), loaded through the materials module's loader
	// (ORGMaterialsMtlx, owner Q1) over the staged MaterialX libraries and orgmlib and the terrain module's libraries, as the terrain
	// material is (BrTerrain.h). Each document is loaded once a run; `material` empty takes its first material. `error` holds the
	// loader's diagnostics when the material does not load (or the build has no MaterialX).
	struct MaterialDocumentGraph {
		std::shared_ptr<const org::materials::graph::MaterialGraph> graph;
		std::string error;
	};
	MaterialDocumentGraph LoadMaterialDocument(const std::string& document, const std::string& material);

	// The images a graph reads (every body's filename literals, as the loader resolved them), once each, and whether the node that
	// reads one decodes sRGB (the importer loads it as an sRGB texture, as a description's colour slots are).
	struct MaterialGraphImage {
		std::string file;
		bool srgb = false;
	};
	std::vector<MaterialGraphImage> MaterialGraphImages(const org::materials::graph::MaterialGraph& graph);
	// The named streams a MaterialX document's material reads (its geompropvalue nodes, org::materials::graph::DeriveMaterialRowTraits), for
	// an importer to extract from the mesh; empty when the document does not load.
	std::vector<std::string> MaterialDocumentStreams(const std::string& document, const std::string& material);

	// A NIF material's description as the Skyrim library's argument block (Materials_Overhaul_Plan.md §11.8, OP11.2): the surface
	// part from the reads and values BuildMaterialDescriptionGraph lowers (textures named and coloured as it names them, each
	// slot's channels and UV set resolved), the identity block from the description's; the shader part keeps its defaults (a
	// description does not carry the NIF's type and flags). skyrim_default's graph for the result equals the description's
	// (MaterialDescriptionGraphTests "skyrim"). Empty for what the block cannot state: terrain, a registered closure kind,
	// additional textures. `textures` (optional) receives the graph's file names, as MaterialDescriptionGraph::textures.
	std::optional<org::materials::skyrim::SkyrimMaterialArguments> SkyrimArgumentsFromDescription(const MaterialDescription& description,
		std::map<std::string, std::shared_ptr<TextureAsset>>* textures = nullptr);

	// The renderer setting that turns on Q8's soft-light transmission for Skyrim sources (OP11.4b, off by default; registered from
	// SARP_SKYRIM_SOFT_LIGHT_TRANSMISSION). SkyrimArgumentsFromDescription reads it into the block's surface part.
	inline constexpr const char* kSkyrimSoftLightTransmissionSetting = "skyrimSoftLightTransmission";
	// The shader part a material is made with: `shader`, but under the test switch BR_TEST_SKYRIM_4B_OFF=1 an ENVMAP type lowers as
	// DEFAULT (OP11.4a's lowering), as the switch drops the rest of OP11.4b's inputs from the surface part.
	org::materials::skyrim::ShaderInputs SkyrimShaderForTest(const org::materials::skyrim::ShaderInputs& shader);
	// Whether a lighting shader part's flag traits (org::materials::skyrim::SkyrimRowFlagsFor) replace the description's: not
	// under BR_TEST_SKYRIM_4B_OFF=1.
	bool SkyrimRowFlagsApply();

	// "height object_triplanar ..." for the set bits, in bit order.
	std::string DescribeDescriptionGraphGaps(uint32_t gaps);
	// The approximations' names: kind_as_base, additional_textures_ignored, optical_inputs_ignored.
	std::string DescribeDescriptionGraphApproximations(uint32_t approximations);

} // namespace br::materials
