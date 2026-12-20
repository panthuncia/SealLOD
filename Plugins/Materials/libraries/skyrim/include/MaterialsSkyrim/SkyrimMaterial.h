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
//            set's paths by slot and the lighting attributes. The functions read its values from OP11.4 on (skyrim_base); with
//            `property` None (none known) they lower the surface part alone.
//   surface  the reads and values the surface is lowered from, as the importer and the host resolved them (texture files and
//            their colour spaces, decodes and UV sets, the height and displacement a host found or baked, the values a Community
//            Shaders PBR record sets). OP11.2's function body reads only these: it is today's lowering of a NIF material, so a
//            material converts to the same program it did as a description.
//   identity row metadata, not graph input: the host's source identity, semantic family, surface flags and diagnostic reason,
//            which the host's identity hook writes unchanged (Q9).
//
// Each function is a mapping of the block onto one br_openpbr_surface call (SkyrimSurfaceArguments), so a function's version is
// br_openpbr_surface's and its coalescing family that function's (OP11.4a, provisional: Materials_Cutover.md W276, not MaterialX
// node tables). OP11.4a builds skyrim_default, skyrim_parallax and skyrim_glow; a type with no function of its own yet lowers as
// the default and is counted (SkyrimFunctionFor), never silent.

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
	// 3 (OP11.4b): SurfaceInputs::environmentMask, softLight, softLightTransmission, normalAlphaSpecularMask.
	// 4 (OP11.5a): SurfaceInputs::innerLayer, backlight.
	// 5 (OP11.5b): SkyrimMaterialArguments::pbr, the raw Community Shaders PBR record.
	inline constexpr uint32_t kSkyrimArgumentsVersion = 5;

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
		None = 0,     // no shader property, or none known (lit from the surface part alone)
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

	// The flag words' bits the functions read (BSLightingShaderProperty's SLSF1 and SLSF2, as BRNifly exports them).
	inline constexpr uint32_t kFlag1Specular = 1u << 0;
	inline constexpr uint32_t kFlag1VertexAlpha = 1u << 3;
	inline constexpr uint32_t kFlag1EnvironmentMapping = 1u << 7;
	inline constexpr uint32_t kFlag1Parallax = 1u << 11;
	inline constexpr uint32_t kFlag1OwnEmit = 1u << 22;
	inline constexpr uint32_t kFlag1Decal = 1u << 26;
	inline constexpr uint32_t kFlag1DynamicDecal = 1u << 27;
	inline constexpr uint32_t kFlag1ParallaxOcclusion = 1u << 28;
	inline constexpr uint32_t kFlag2ZBufferWrite = 1u << 0;
	inline constexpr uint32_t kFlag2DoubleSided = 1u << 4;
	inline constexpr uint32_t kFlag2VertexColors = 1u << 5;
	inline constexpr uint32_t kFlag2GlowMap = 1u << 6;
	inline constexpr uint32_t kFlag2SoftLighting = 1u << 25;
	inline constexpr uint32_t kFlag2RimLighting = 1u << 26;
	inline constexpr uint32_t kFlag2BackLighting = 1u << 27;
	inline constexpr uint32_t kFlag2TreeAnim = 1u << 29;

	// What a shape's shader property says. `property` None means none is known (a host that made the block from a description
	// alone): the functions then lower the surface part alone, as OP11.2's body did.
	struct ShaderInputs {
		ShaderProperty property = ShaderProperty::None;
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

		// The texture set's slots the reads above do not cover, as the host resolved them (OP11.4b): slot 5's environment mask
		// (skyrim_envmap's specular weight, channels[0]) and slot 2's soft-light map on a soft-, rim- or back-lit shape (the
		// colour of Q8's transmission, rgb).
		TextureSlot environmentMask;
		TextureSlot softLight;
		// OP11.5a: slot 6's inner layer (skyrim_multilayer_parallax, rgb) and slot 7's map (a skin's specular map, channels[0];
		// the back-light mask of a back-lit shape, not read: W282). On FACE and SKINTINT, slot 2 (softLight above) is the skin's
		// subsurface map.
		TextureSlot innerLayer;
		TextureSlot backlight;
		// Q8 (provisional): soft, rim and back lighting as thin-walled diffuse transmission, when the host turns it on (SARP's
		// setting, off by default: BasicRenderer's skyrimSoftLightTransmission).
		bool softLightTransmission = false;
		// The normal map's alpha is the specular mask (with the specular flag, as the engine reads it). A host clears it when its
		// normal maps carry no mask.
		bool normalAlphaSpecularMask = true;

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

	// Community Shaders' glint parameters as its records state them (CS Glints2023: the engine sends 40 - logMicrofacetDensity).
	struct CommunityShadersGlint {
		bool enabled = false;
		double screenSpaceScale = 1.5;
		double logMicrofacetDensity = 40.0;
		double microfacetRoughness = 0.015;
		double densityRandomization = 2.0; // no counterpart in the slab glint; carried, not read
		bool operator==(const CommunityShadersGlint&) const = default;
	};

	// Which Community Shaders PBR record a material has: a texture set's (PBRTextureSets, every value), a NIF texture patch's
	// (PBRNifPatcher: no coat or fuzz values, its subsurface behind its flags), or none.
	enum class CommunityShadersRecord : uint8_t { None = 0, TextureSet = 1, NifTexture = 2 };

	// The raw Community Shaders PBR record (OP11.5b; the block's `pbr` part), as CS's JSON states it, plus the material object's
	// (PBRMaterialObjects) when one applies. skyrim_pbr reads its values; the reads stay the surface part's (the host binds the
	// texture set's maps there: RMAOS as roughness (r), metalness (g) and occlusion (b), feature map 0 as the coat's colour (rgb) and
	// weight (a), feature map 1 as the fuzz's, the emissive map, the displacement as the height).
	struct CommunityShadersPbrInputs {
		CommunityShadersRecord record = CommunityShadersRecord::None;
		double roughnessScale = 1.0;
		double displacementScale = 1.0;
		double specularLevel = 0.04; // the dielectric's F0
		std::array<double, 3> subsurfaceColor{ 1.0, 1.0, 1.0 };
		double subsurfaceOpacity = 0.0;
		std::array<double, 3> coatColor{ 1.0, 1.0, 1.0 };
		double coatStrength = 1.0;
		double coatRoughness = 1.0;
		double coatSpecularLevel = 0.04; // the coat's F0
		double innerLayerDisplacementOffset = 0.0; // carried, not read (W290)
		std::array<double, 3> fuzzColor{ 1.0, 1.0, 1.0 };
		double fuzzWeight = 0.0;
		// A NIF texture patch's flags.
		bool emissive = false;
		bool parallax = false;
		bool subsurface = false;
		bool subsurfaceFoliage = false;
		CommunityShadersGlint glint;
		// The material object's (PBRMaterialObjects: Community Shaders' projected material; carried, only its glint read: it wins
		// when it renders, as today's lowering reads it; W290).
		bool materialObject = false;
		std::array<double, 3> baseColorScale{ 1.0, 1.0, 1.0 };
		double materialRoughness = 1.0;
		double materialSpecularLevel = 1.0;
		CommunityShadersGlint materialGlint;
		bool operator==(const CommunityShadersPbrInputs&) const = default;

		bool Present() const { return record != CommunityShadersRecord::None; }
	};

	// Whether a Community Shaders glint draws (CS clamps the log density to [1, 40] and draws the smooth lobe at or below 1.1).
	bool CommunityShadersGlintRenders(const CommunityShadersGlint& glint);

	struct SkyrimMaterialArguments {
		std::string name;
		ShaderInputs shader;
		SurfaceInputs surface;
		IdentityBlock identity;
		CommunityShadersPbrInputs pbr; // version 5
	};

	// skyrim_pbr's structure (OP11.5b, D182 (c); the plan's §13 "OP11.5b choices"). Exact (the default): the coat, fuzz and
	// subsurface are built where the record weights them or binds their feature map (today's lowering). Full: always built,
	// their weights values (zero where the record has none), so a material's program depends only on its reads, coverage, sides
	// and glint (skyrim_pbr's closed set 48 programs against Exact's 384) but a plain material evaluates all three: measured
	// 2.1x EvaluateMaterialGroups and 3.6x PathTrace on a fullscreen panel (D193), so a test switch only (BasicRenderer's
	// BR_TEST_SKYRIM_PBR_FULL=1). Process-wide; read where a graph is built.
	enum class SkyrimPbrStructure : uint8_t { Full = 0, Exact = 1 };
	void SetSkyrimPbrStructure(SkyrimPbrStructure structure);
	SkyrimPbrStructure GetSkyrimPbrStructure();

	bool operator==(const SurfaceInputs& a, const SurfaceInputs& b);
	bool operator==(const SkyrimMaterialArguments& a, const SkyrimMaterialArguments& b);

	// The library's functions (§11.8.3.1). Built: default, parallax, glow (OP11.4a), envmap (OP11.4b), multilayer parallax, snow,
	// skin, hair and eye (OP11.5a), pbr with a Community Shaders record (OP11.5b; without one, a surface part of PBR values lowers
	// as the default, counted); land is the terrain module's.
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

	// The row's flag traits a lighting shader part states (OP11.4b; the description's brnifly* fields): vertex alpha, z-write and
	// the two decal bits. A shader part that is not a lighting one states none (nullopt): the host keeps its own.
	struct SkyrimRowFlags {
		bool vertexAlpha = false;
		bool zBufferWrite = true;
		bool decal = false;
		bool dynamicDecal = false;
		bool operator==(const SkyrimRowFlags&) const = default;
	};
	std::optional<SkyrimRowFlags> SkyrimRowFlagsFor(const ShaderInputs& shader);

	// The functions' provisional constants (OP11.5a, owner away; Materials_Overhaul_Plan.md §13 "OP11.5a choices").
	inline constexpr double kMultiLayerDepthUnit = 1.0 / 1024.0; // texture coordinates per unit of inner-layer thickness (the engine's)
	inline constexpr double kMultiLayerCoverIor = 1.31;           // ice
	inline constexpr double kMultiLayerCoverRoughness = 0.1;      // the cover without the specular flag
	inline constexpr double kSnowGlintDensity = 2.0e7;            // per UV area (the glint demo's sparse density)
	inline constexpr double kSnowGlintMicroRoughness = 0.02;
	inline constexpr double kSkinSubsurfaceWeight = 0.5;          // without a rolloff (Skyrim's NIFs carry none: W268)
	inline constexpr std::array<double, 3> kSkinSubsurfaceRadius{ 0.0037, 0.0014, 0.0007 }; // metres (human skin's mean free path)
	inline constexpr double kHairAnisotropy = 0.8;
	inline constexpr double kEyeCorneaIor = 1.376;
	inline constexpr double kEyeCorneaRoughness = 0.02;

	// skyrim_default's version: its body is br_openpbr_surface's call, so it is that function's version.
	inline constexpr uint32_t kSkyrimDefaultVersion = kOpenPBRSurfaceVersion;

	// The block lowered to br_openpbr_surface's arguments: the surface part (OP11.2's lowering of a NIF material), then, with a
	// lighting shader part, skyrim_base's values over it (roughness from glossiness, F0 from specular colour and strength masked by
	// the normal map's alpha, emission from the emissive colour and the glow map, sides from the double-sided flag, soft lighting
	// as transmission when the host turns it on) and the built function's (OP11.4b-OP11.5a, provisional values; the plan's §11.8
	// "As built, OP11.5"):
	//   skyrim_envmap               F0 times the environment mask and scale;
	//   skyrim_multilayer_parallax  slot 6's inner layer under the diffuse where its alpha is below 1, at the depth
	//                               thickness / 1024 (the engine's unit) and the refraction scale, under a dielectric cover (a coat:
	//                               weight the envmap strength, IOR 1.31, roughness from glossiness with the specular flag);
	//   skyrim_snow                 a glint on the base's specular (density kSnowGlintDensity);
	//   skyrim_skin                 SKINTINT's tint on the base; volumetric subsurface, weight the rolloff (else kSkinSubsurfaceWeight),
	//                               colour the base times slot 2's subsurface map, radius kSkinSubsurfaceRadius; slot 7's specular map
	//                               in place of the normal map's alpha; no Q8 transmission;
	//   skyrim_hair                 the hair tint on the base; anisotropic specular, stretched across the tangent (strands along v);
	//   skyrim_eye                  a coat over the iris (the cornea: weight the eye cubemap scale times slot 5's mask, IOR 1.376);
	//   skyrim_pbr                  (a Community Shaders record, `pbr`; skyrim_base does not apply) F0 the specular level, roughness
	//                               the scale (times RMAOS red), metal F0 the base colour, the coat's IOR its specular level; coat,
	//                               fuzz and subsurface always present (SkyrimPbrStructure::Full), weighted by the record; the
	//                               record's or material object's glint.
	// Exposed for a host's proxy arguments and tests.
	OpenPBRSurfaceArguments SkyrimSurfaceArguments(const SkyrimMaterialArguments& arguments);

	// The material: one call of the function SkyrimFunctionFor builds.
	MaterialGraph BuildSkyrimMaterial(const SkyrimMaterialArguments& arguments);

	// The block, field by field (little-endian, every field written, no padding: two equal blocks give equal bytes), after a
	// header naming kSkyrimArgumentsVersion. Read fails (false, `arguments` unspecified) on another version or a short or long
	// buffer, never misreads.
	void WriteSkyrimMaterialArguments(const SkyrimMaterialArguments& arguments, std::string& out);
	// The shader part alone, field by field as in the block (appended to `out`; a host's cache key).
	void WriteSkyrimShaderInputs(const ShaderInputs& shader, std::string& out);
	bool ReadSkyrimMaterialArguments(std::string_view bytes, SkyrimMaterialArguments& arguments);

} // namespace slab::mg::library::skyrim
