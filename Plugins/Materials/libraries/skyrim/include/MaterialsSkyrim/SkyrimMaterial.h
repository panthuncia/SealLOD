#pragma once

// The Skyrim material library (Materials_Overhaul_Plan.md §11.8.3.1, OP11; owner Q3 (b), provisional): Skyrim's lighting-shader
// materials as one library call plus an argument block, as the glTF library is (SlabCore/MaterialLibrary.h GltfMaterialArguments,
// BuildGltfMaterial). Importers fill SkyrimMaterialArguments (BasicRenderer's NIF importer from BRNifly's export, a host's asset
// bridge and protocol path), content caches store it (WriteSkyrimMaterialArguments, field by field), and BuildSkyrimMaterial
// makes the graph. This target depends on SlabCore only; the generic module (SlabCore, ORGMaterials) names nothing of Skyrim
// (MaterialsModuleOwnBoundaryAudit).
//
// The block has three parts:
//   shader   what the NIF's shader property says: the lighting-shader type, both flag words, the alpha property, the texture
//            set's paths by slot and the lighting attributes. Recorded as the source; the functions read it from OP11.4 on.
//   surface  the reads and values the surface is lowered from, as the importer and the host resolved them (texture files and
//            their colour spaces, decodes and UV sets, the height and displacement a host found or baked, the values a Community
//            Shaders PBR record sets). OP11.2's function body reads only these: it is today's lowering of a NIF material, so a
//            material converts to the same program it did as a description.
//   identity row metadata, not graph input: the host's source identity, semantic family, surface flags and diagnostic reason,
//            which the host's identity hook writes unchanged (Q9).
//
// OP11.2 builds one function, skyrim_default, for every lighting-shader type: its body is br_openpbr_surface called with the
// surface part (SkyrimSurfaceArguments), so the function's version is br_openpbr_surface's and program identities do not move.
// The per-type functions (skyrim_parallax, skyrim_glow, ...) and the MaterialX documents they are written in arrive in OP11.4
// and OP11.5 (§11.8.3.1's table); until then every type lowers as the default, and a type with no function of its own is
// counted (SkyrimFunctionFor), never silent.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialLibrary.h"

namespace slab::mg::library::skyrim {

	// The argument block's serialized layout (WriteSkyrimMaterialArguments). Bump with any change to the fields written; a
	// content cache that stores the block names this version beside its own.
	// 2 (OP11.2b): LightingAttributes::softLighting.
	inline constexpr uint32_t kSkyrimArgumentsVersion = 2;

	// BSLightingShaderProperty's shader types, in the game's order (BRNifly main.cpp kLightingShaderTypeNames).
	enum class ShaderType : uint32_t {
		Default = 0,
		EnvironmentMap = 1,
		GlowMap = 2,
		Parallax = 3,
		Face = 4,
		SkinTint = 5,
		HairTint = 6,
		ParallaxOcclusion = 7,
		MultiTextureLandscape = 8,
		LodLandscape = 9,
		Snow = 10,
		MultiLayerParallax = 11,
		TreeAnim = 12,
		LodObjects = 13,
		MultiIndexSnow = 14,
		LodObjectsHd = 15,
		Eye = 16,
		Cloud = 17,
		LodLandscapeNoise = 18,
		MultiTextureLandscapeLodBlend = 19,
		Dismemberment = 20,
		Count = 21,
	};
	const char* ShaderTypeName(ShaderType type); // "DEFAULT" ... "DISMEMBERMENT"; "UNKNOWN" past Count

	// Which shader property the shape has.
	enum class ShaderProperty : uint8_t {
		None = 0,     // no shader property (lit as the default)
		Lighting = 1, // BSLightingShaderProperty: `type` applies
		Effect = 2,   // BSEffectShaderProperty (stays on its own path, a W row; §11.8.3.1)
	};

	// The texture set's slots (BSShaderTextureSet; the meaning of slots 2, 3 and 7 depends on the type).
	enum TextureSetSlot : uint32_t {
		kSlotDiffuse = 0,
		kSlotNormal = 1,
		kSlotGlow = 2,        // glow, skin, detail or the soft-light map
		kSlotHeight = 3,      // height or parallax
		kSlotEnvironment = 4, // the cubemap
		kSlotEnvironmentMask = 5,
		kSlotInner = 6,       // multilayer parallax's inner layer, or the tint mask
		kSlotBacklight = 7,   // backlight or specular
		kSlotUnused = 8,
		kTextureSetSlots = 9,
	};

	// BSLightingShaderProperty's attributes and its subclasses' (environment map, multilayer parallax, eye, tints), as the NIF
	// stores them. Unread attributes keep these defaults.
	struct LightingAttributes {
		std::array<double, 2> uvOffset{ 0.0, 0.0 };
		std::array<double, 2> uvScale{ 1.0, 1.0 };
		std::array<double, 3> emissiveColor{ 0.0, 0.0, 0.0 };
		double emissiveMultiple = 1.0;
		double alpha = 1.0;
		double glossiness = 80.0;
		std::array<double, 3> specularColor{ 1.0, 1.0, 1.0 };
		double specularStrength = 1.0;
		double refractionStrength = 0.0;
		double softLighting = 0.0;      // Skyrim's lighting effect 1 (the soft-lighting flag's wrap; Q8)
		double rimLightPower = 0.0;     // lighting effect 2
		double backLightPower = 0.0;    // Fallout 4's; Skyrim's NIFs have none (BRNifly does not export it, W268)
		double subsurfaceRolloff = 0.0; // Fallout 4's; likewise
		double environmentMapScale = 1.0;
		std::array<double, 3> skinTintColor{ 1.0, 1.0, 1.0 };
		std::array<double, 3> hairTintColor{ 1.0, 1.0, 1.0 };
		double parallaxInnerLayerThickness = 0.0;
		double parallaxRefractionScale = 1.0;
		std::array<double, 2> parallaxInnerLayerTextureScale{ 1.0, 1.0 };
		double parallaxEnvmapStrength = 1.0;
		double eyeCubemapScale = 1.0;
		bool operator==(const LightingAttributes&) const = default;
	};

	struct ShaderInputs {
		ShaderProperty property = ShaderProperty::Lighting;
		ShaderType type = ShaderType::Default;
		uint32_t flags1 = 0;
		uint32_t flags2 = 0;
		bool alphaProperty = false;  // the shape has an NiAlphaProperty
		uint32_t alphaFlags = 0;     // its flags (bit 0 blend, bit 9 test)
		uint32_t alphaThreshold = 0; // its test threshold, 0 to 255
		std::array<std::string, kTextureSetSlots> textures; // the texture set's paths as the NIF names them; empty: unbound
		LightingAttributes lighting;
		bool operator==(const ShaderInputs&) const = default;
	};

	// The transparency policy's request, as a description's blend state states it.
	enum class AlphaPolicy : uint8_t { Infer = 0, Opaque = 1, Mask = 2, Blend = 3 };

	// OpenPBR's parameters, as the canonical material the surface is lowered from: a Community Shaders PBR material's own, or a
	// legacy material's translation (BasicRenderer's TranslateLegacyMaterialDescriptionToOpenPBR). Numbers only.
	struct OpenPBRValues {
		double baseWeight = 1.0;
		std::array<double, 3> baseColor{ 0.8, 0.8, 0.8 };
		double baseDiffuseRoughness = 0.0;
		double baseMetalness = 0.0;
		double subsurfaceWeight = 0.0;
		std::array<double, 3> subsurfaceColor{ 0.8, 0.8, 0.8 };
		double subsurfaceRadius = 1.0;
		std::array<double, 3> subsurfaceRadiusScale{ 1.0, 0.5, 0.25 };
		double subsurfaceScatterAnisotropy = 0.0;
		double specularWeight = 1.0;
		std::array<double, 3> specularColor{ 1.0, 1.0, 1.0 };
		double specularRoughness = 0.3;
		double specularRoughnessAnisotropy = 0.0;
		double specularIor = 1.5;
		std::array<double, 2> specularAnisotropyRotationCosSin{ 1.0, 0.0 };
		double coatWeight = 0.0;
		std::array<double, 3> coatColor{ 1.0, 1.0, 1.0 };
		double coatRoughness = 0.0;
		double coatIor = 1.6;
		double fuzzWeight = 0.0;
		std::array<double, 3> fuzzColor{ 1.0, 1.0, 1.0 };
		double fuzzRoughness = 0.5;
		double transmissionWeight = 0.0;
		std::array<double, 3> transmissionColor{ 1.0, 1.0, 1.0 };
		double transmissionDepth = 0.0;
		std::array<double, 3> transmissionScatter{ 0.0, 0.0, 0.0 };
		double transmissionScatterAnisotropy = 0.0;
		double transmissionDispersionScale = 0.0;
		double transmissionDispersionAbbeNumber = 20.0;
		double thinFilmWeight = 0.0;
		double thinFilmThickness = 0.5; // micrometres
		double thinFilmIor = 1.4;
		double emissionLuminance = 0.0;
		std::array<double, 3> emissionColor{ 1.0, 1.0, 1.0 };
		double geometryOpacity = 1.0;
		bool geometryThinWalled = false;
		bool operator==(const OpenPBRValues&) const = default;
	};

	// The surface's reads and values (the block's surface part). A texture read is a TextureSlot whose file is present when
	// bound: the importer's path, which a host may replace by its asset's file and colour space at bind (as glTF slots are).
	// Colour reads carry their four channels; scalar reads their channels[0].
	struct SurfaceInputs {
		bool openPBR = false;      // `values` are a PBR material's own (Community Shaders), not a legacy translation
		OpenPBRValues values;
		std::array<double, 3> legacyF0{ 0.04, 0.04, 0.04 }; // a legacy material's dielectric F0

		TextureSlot base;          // the diffuse
		TextureSlot metalness;
		TextureSlot roughness;
		TextureSlot emission;
		std::array<double, 3> emissiveColor{ 0.0, 0.0, 0.0 }; // the legacy emissive, times emissiveFactor (wins when non-zero)
		double emissiveFactor = 1.0;
		NormalSlot normal;         // invertGreen: the map is OpenGL-convention (the body converts to the frame's convention)
		TextureSlot occlusion;
		double occlusionStrength = 1.0;
		TextureSlot coatWeight, coatColor, coatRoughness;
		TextureSlot fuzzWeight, fuzzColor, fuzzRoughness;

		// Height: a height map, or the diffuse's alpha (heightFromBaseAlpha) when no map wins. Parallax unless `displacement`
		// (object Reyes: the height map drives the displacement output) or `objectTriplanar` (no parallax).
		TextureSlot height;
		bool heightFromBaseAlpha = false;
		double heightScale = 0.05;
		bool displacement = false;
		double displacementMin = 0.0;
		double displacementMax = 0.0;
		bool displacementAtlas = false; // the height is an object atlas: read in its UV set as stored (no UV transform)
		bool objectTriplanar = false;
		double objectTexelDensity = 1.0;

		bool glint = false;
		double glintDensity = 1.0e6;
		double glintMicroRoughness = 0.02;
		double glintFilterWidth = 1.0;

		AlphaPolicy alphaPolicy = AlphaPolicy::Infer;
		double opacityFactor = 1.0; // the opacity constant (below 1: transparent and two-sided)
		TextureSlot opacity;
		double alphaCutoff = 0.5;
		bool forceTwoSided = false;
		bool baseAlphaVaries = false; // the diffuse's alpha is not all opaque (the host resolves it from the texture): two-sided

		// One affine map on every read but an atlas height: KHR_texture_transform's terms (Skyrim's UV offset and scale).
		std::array<double, 2> uvOffset{ 0.0, 0.0 };
		std::array<double, 2> uvScale{ 1.0, 1.0 };
		double uvRotation = 0.0;
	};

	// Row metadata the host's identity hook writes (Q9); not graph input.
	struct IdentityBlock {
		uint64_t sourceMaterialIdentity = 0;
		uint32_t semanticFamily = 0;
		uint32_t surfaceFlags = 0;
		uint32_t diagnosticReason = 0;
		bool operator==(const IdentityBlock&) const = default;
	};

	struct SkyrimMaterialArguments {
		std::string name;
		ShaderInputs shader;
		SurfaceInputs surface;
		IdentityBlock identity;
	};

	bool operator==(const SurfaceInputs& a, const SurfaceInputs& b);
	bool operator==(const SkyrimMaterialArguments& a, const SkyrimMaterialArguments& b);

	// The library's functions (§11.8.3.1). OP11.2 builds Default only.
	enum class SkyrimFunction : uint8_t {
		Default = 0,
		Parallax,
		Glow,
		Pbr,
		EnvironmentMap,
		MultiLayerParallax,
		Snow,
		Skin,
		Hair,
		Eye,
		Land, // the land types: terrain stays the terrain module's program (OD28)
		Count,
	};
	const char* SkyrimFunctionName(SkyrimFunction function); // "skyrim_default" ...

	// The function a material's type and inputs select (§11.8.3.1's table) and the one it is built with: `built` falls back to
	// Default for a function not built yet; `fallback` says so, for the host to count.
	struct SkyrimFunctionChoice {
		SkyrimFunction selected = SkyrimFunction::Default;
		SkyrimFunction built = SkyrimFunction::Default;
		bool fallback = false;
	};
	SkyrimFunctionChoice SkyrimFunctionFor(const SkyrimMaterialArguments& arguments);

	// skyrim_default's version: OP11.2's body is br_openpbr_surface's call, so it is that function's version.
	inline constexpr uint32_t kSkyrimDefaultVersion = kOpenPBRSurfaceVersion;

	// The surface part lowered to br_openpbr_surface's arguments (today's lowering of a NIF material; exposed for a host's proxy
	// arguments and for tests).
	OpenPBRSurfaceArguments SkyrimSurfaceArguments(const SkyrimMaterialArguments& arguments);

	// The material: one call of the function SkyrimFunctionFor builds.
	MaterialGraph BuildSkyrimMaterial(const SkyrimMaterialArguments& arguments);

	// The block, field by field (little-endian, every field written, no padding: two equal blocks give equal bytes), after a
	// header naming kSkyrimArgumentsVersion. Read fails (false, `arguments` unspecified) on another version or a short or long
	// buffer, never misreads.
	void WriteSkyrimMaterialArguments(const SkyrimMaterialArguments& arguments, std::string& out);
	bool ReadSkyrimMaterialArguments(std::string_view bytes, SkyrimMaterialArguments& arguments);

} // namespace slab::mg::library::skyrim
