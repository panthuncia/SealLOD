#pragma once

// The material library's graph functions (Materials_Overhaul_Plan.md §9; docs/material/Materials_Cutover.md stage 1). A
// library function is a GraphFunction built with the builder API, so the renderer and the preprocessor reach it without
// MaterialX (OD14). An importer calls it once per material with that material's values; the result is a MaterialGraph whose
// root body calls the function exactly once, which makes the material a member of the function's coalescing family
// (MaterialCompiler.h FamilySpec).
//
// br_openpbr_surface is the function every MaterialDescription lowers through (OD10: the description is its argument struct;
// BasicRenderer's MaterialDescriptionGraph.cpp fills the arguments). Its meaning, per closure:
//   base   br_slab: diffuse_albedo = B (1 - m), f0 = mix(F0d, B s, m), roughness r, diffuse_roughness, emission E, normal N
//          with B = base_color * texel.rgb * color0 (the vertex colour stream, white when absent), m = metalness * texel,
//          r = roughness * texel, F0d and s the dielectric F0 and the metal F0 scale (the importer folds OpenPBR's
//          specular_color, specular_ior and specular_weight, or a legacy RGB F0, into them). f90 is left unconnected: storage
//          takes saturate(50 F0) for a simple pixel (Materials_Storage_Layout.md).
//   coat   Layer(Weight(br_slab medium, w_c), base, 1 mm): f0 from coat_ior, transmittance sqrt(coat_color * texel) for one
//          passage (OpenPBR's coat_color is the round trip), its own roughness, the geometric normal.
//   fuzz   Layer(Weight(br_fuzz, w_f), below, 0): colour and roughness times texels; the base's mapped normal when there is no
//          coat, else the geometric normal (as the transitional writer lights it).
//   cover  Weight(surface, opacity * base alpha * opacity texel) when the alpha mode is not opaque.
//   occlusion  mix(1, texel, strength) when an occlusion texture is bound (glTF's occlusion strength).
//   normal  MaterialX normalmap of the decoded texel with the scale on x and y (glTF's normal scale); channel swizzles, an
//          inverted green and Z reconstruction from two channels are decoded first; negate flips the result; object-space maps
//          take transformnormal from object to world instead.
// Texture coordinates: every texture reads its UV set through the material's one affine transform (KHR_texture_transform),
// given in D3D texture space and applied in MaterialX space (language reference §1.2), so class 1 coverage still sees an
// affine function of one UV set.
// Parallax (Materials_Cutover.md stage 4b): with a height texture, br_parallax_uv marches it at the height's transformed
// coordinate, and every texture in the height's UV set reads at the marched coordinate (the surface only: coverage reads the
// unmarched one, so the function then exports its coverage). The march's tangent frame is the frame of the transformed
// coordinate: the normal map's UV set when there is one, else the height's, with the affine map applied to it.
// Displacement (Materials_Cutover.md stage 4c): with `displacement` set, the height texture drives the function's displacement
// output instead of parallax: a scalar along the normal in object units, mix(displacement_min, displacement_max, saturate(h)) with
// h the height texel's channels[0], times the host value displacementScaleInput names (a renderer's global scale). The host decides
// where it applies (Reyes dicing, say) and may fade it; the function knows no geometry representation. The stage samples at the host's gradients: a host that dices
// passes none, so the base mip. With heightUntransformed the height reads its UV set as stored, clamped to [0, 1], not through
// the material's UV transform: a texture baked in its own UV layout (an atlas).
//
// Object triplanar (Materials_Cutover.md stage 4d): with objectTriplanar, every texture slot but the height reads through brlib's
// br_object_triplanar (MaterialLibraryFunctions.h, a function written in MaterialX) at the object position and normal, with
// object_texel_density repeats per object unit, instead of its UV set: UV sets and the UV transform do not apply. A
// tangent-space normal map reads through br_object_triplanar_normal (each plane's texel decoded with the slot's channels, Z
// reconstruction and signs, then turned into the plane's object-space normal; no scale). An object-space normal map and a
// displacement height still read their UV sets. There is no parallax.
//
// Registered closure kinds (Materials_Cutover.md stage 4e): with kindNode set, the base is a closure of that kind's node (its
// schema, MaterialGraph.h RegisteredKindSchema) instead of br_slab, as the fixed path turns closure 0 into the kind (FromBase
// of the base's Slab parameters). Each Slab-role input of the schema takes the base's value: diffuse albedo, F0, F90 (derived,
// saturate(50 F0)), roughness, diffuse roughness, emission, the mapped normal, and the glint inputs when glints are on. The kind's
// Record inputs are parameters kind_<input>, filled in record order from kindParameters (KindRecordValues: missing components
// take the input's default); the program encodes the record on the GPU (SlabRegisteredClosureKindEncodeRecord). Coat and fuzz layer over
// the kind's closure as over br_slab.
//
// What is structure: which closures exist, the base's closure kind, which textures are bound for normal and occlusion, every texture's UV set, channels
// and colour space, the alpha mode, glints. What is instance data: every number. Bound textures of the optional slots
// (OpenPBRSurfaceFamily) are family arguments: an absent one specialises the program and coalesces onto the maximal one.
// An absent slot reads its canonical binding (UV set 0; the glTF packing: metalness blue, roughness green, sheen roughness
// alpha, other scalars red; colour slots sRGB). Members whose bound slots match that share one family; others form their own.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProcedurals.h"
#include "SlabCore/MaterialReference.h"

namespace slab::mg {
	class ProviderRegistry; // MaterialProviders.h
}

namespace slab::mg::library {

	inline constexpr const char* kOpenPBRSurfaceFunction = "ND_br_openpbr_surface";
	inline constexpr const char* kOpenPBRSurfaceNode = "br_openpbr_surface";
	// Bumped with any change to the function's body: it enters FamilySpec and the inlined-function list (CompileResult::functions).
	// 2: OP5 stage 4b (the height slot, parallax). 3: OP5 stage 4c (the displacement output). 4: OP5 stage 4d (object triplanar).
	// 5: OP5 stage 4e (a registered closure kind as the base). 6: Mask does not weigh the surface by its coverage (the coverage
	// is its own output, so a masked pixel that passed its alpha test is not dimmed by its alpha).
	inline constexpr uint32_t kOpenPBRSurfaceVersion = 6;

	// br_parallax_uv (Materials_Cutover.md stage 4b, decision C9): parallax occlusion mapping as a custom node, HLSL in the
	// materials module (MaterialsShaders/include/materialParallax.hlsli BrParallaxUv), ParallaxUvTwin its CPU twin. Inputs, in
	// order: heightmap (a texture handle), channel (static integer), texcoord (MaterialX space; rule passthrough, so it arrives
	// as a dual and the output takes its gradients), scale (the height range in texture coordinates), steps (the step cap),
	// tangent and bitangent (the coordinate's frame, world, along +u and +v), normal (world), view (from the camera to the
	// sample, world). Output texcoord_out. Pure, stage surface.
	inline constexpr const char* kParallaxUvDefinition = "ND_br_parallax_uv";
	inline constexpr const char* kParallaxUvNode = "br_parallax_uv";
	inline constexpr const char* kParallaxUvHlslFile = "MaterialsShaders/include/materialParallax.hlsli";
	inline constexpr const char* kParallaxUvHlslFunction = "BrParallaxUv";
	// The fixed path's step cap: max(kParallaxMinSteps, ceil(kParallaxMaxSteps x)) for a host step input x in [0, 1].
	inline constexpr double kParallaxMaxSteps = 16.0;
	inline constexpr double kParallaxMinSteps = 4.0;
	CustomNodeDef ParallaxUvDef();
	// The march on the CPU, in float like the HLSL. The reference carries no gradients, so its step count is the cap there.
	CustomNodeTwin ParallaxUvTwin();
	// Registers the CPU twins of the library's custom nodes (br_parallax_uv) in a reference's inputs.
	void AddLibraryCustomTwins(ReferenceInputs& inputs);

	// KHR_texture_transform as glTF states it: u' = cos(r) sx u + sin(r) sy v + offset.u, v' = -sin(r) sx u + cos(r) sy v +
	// offset.v in glTF's texture space (D3D's, v down).
	struct GltfTextureTransform {
		std::array<double, 2> offset{ 0.0, 0.0 };
		std::array<double, 2> scale{ 1.0, 1.0 };
		double rotation = 0.0; // radians
		bool operator==(const GltfTextureTransform&) const = default;
		bool IsIdentity() const { return *this == GltfTextureTransform{}; }
	};

	// One texture read. An empty file is an absent texture, unless the slot reads a procedural.
	struct TextureSlot {
		std::string file;
		ColorSpace colorSpace = ColorSpace::Data;
		// Which texel channel feeds each component the slot reads (colour slots read 3, scalar slots read channels[0]).
		std::array<uint8_t, 4> channels{ 0, 1, 2, 3 };
		uint32_t uvSet = 0;
		// KHR_texture_procedurals (OP9.5c; br_gltf_material only): the slot reads output `proceduralOutput` (empty: the first) of
		// GltfMaterialArguments::procedurals[procedural] instead of a file; -1 for none. The file is then empty.
		int32_t procedural = -1;
		std::string proceduralOutput;
		// KHR_texture_transform on this read (br_gltf_material: one per slot; a procedural slot takes none, as the extension
		// says). br_openpbr_surface ignores it: OpenPBRSurfaceArguments::uvTransform applies to every read there.
		GltfTextureTransform transform;
		bool Present() const { return !file.empty() || procedural >= 0; }
	};

	struct NormalSlot {
		TextureSlot texture; // channels[0..2] select x, y, z
		bool objectSpace = false;   // an object-space map: transformnormal from object to world, no tangent frame
		bool reconstructZ = false;  // two-channel map: z = sqrt(1 - x^2 - y^2)
		bool invertGreen = false;   // the decoded y is negated (OpenGL convention; under object triplanar, the plane's second axis)
		bool negate = false;        // the decoded normal is negated
		double scale = 1.0;         // scales the decoded x and y (tangent-space maps only)
	};

	// uv' = M uv + offset in D3D texture space (v down): u' = m[0] u + m[1] v + offset[0], v' = m[2] u + m[3] v + offset[1].
	struct UvTransform {
		std::array<double, 4> m{ 1.0, 0.0, 0.0, 1.0 };
		std::array<double, 2> offset{ 0.0, 0.0 };
	};

	struct OpenPBRSurfaceArguments {
		std::string name;

		std::array<double, 3> baseColor{ 0.8, 0.8, 0.8 };
		TextureSlot baseColorTexture;
		bool vertexColor = true; // multiply the base colour by stream color0 (default white)
		// An inner layer seen through the base (OP11.5a, a host's multilayer parallax): where the base colour texture's alpha is below
		// 1 its rgb gives way to the inner texture's, mix(base.rgb, inner.rgb, 1 - base.a), read in the base's UV set at
		// uv * innerLayerScale + innerLayerDepth * (d.t, d.b) / max(|d.n|, 0.05) - innerLayerDepth * innerLayerRefraction * (m.t, m.b),
		// d the view (camera to sample), t, b, n the coordinate's frame and geometric normal, m the normal map's (absent: none): the
		// point a ray reaches at the layer's depth (in texture coordinates), shifted by the cover's tilt. Structure when present
		// (and the base colour texture is); the scale, depth and refraction are values. Not under object triplanar.
		TextureSlot innerLayerTexture;
		std::array<double, 2> innerLayerScale{ 1.0, 1.0 };
		double innerLayerDepth = 0.0;
		double innerLayerRefraction = 0.0;
		double metalness = 0.0;
		TextureSlot metalnessTexture;
		double roughness = 0.5;
		TextureSlot roughnessTexture;
		double diffuseRoughness = 0.0;
		std::array<double, 3> dielectricF0{ 0.04, 0.04, 0.04 };
		double metalF0Scale = 1.0;
		// OpenPBR's specular_weight as maps over the dielectric (OP11.4b, a host's specular masks): a present texture's channels[0] multiplies
		// dielectricF0 (an environment mask), and with specularWeightFromNormalAlpha so does the normal map's alpha (a
		// specular mask; read from the normal's own texel, so it needs a normal texture that is not a tangent-space map under object
		// triplanar). Both are structure: absent, the graph has no read.
		TextureSlot specularWeightTexture;
		bool specularWeightFromNormalAlpha = false;
		double specularWeightNormalAlphaAmount = 1.0; // a value: the alpha's mask is 1 + amount * (alpha - 1)
		// OpenPBR's metal edge tint (specular_color, OP10.2): the F82 extension over the base with the tint mix(1, tint, metalness).
		// Absent: Schlick's edge.
		std::optional<std::array<double, 3>> metalEdgeTint;

		std::array<double, 3> emission{ 0.0, 0.0, 0.0 };
		TextureSlot emissionTexture; // multiplies `emission`

		NormalSlot normal; // absent texture: the geometric normal

		TextureSlot occlusionTexture; // absent: no occlusion output
		double occlusionStrength = 1.0;

		bool coat = false;
		double coatWeight = 0.0;
		TextureSlot coatWeightTexture;
		std::array<double, 3> coatColor{ 1.0, 1.0, 1.0 };
		TextureSlot coatColorTexture;
		double coatRoughness = 0.0;
		TextureSlot coatRoughnessTexture;
		double coatIor = 1.6;
		// OpenPBR's coat over the base (OP10.2; OpenPBR 1.1 §5): with the coat's weight w, the base's dielectric F0 is
		// mix(dielectricF0, dielectricF0UnderCoat, w) (its IOR relative to the coat's), and its roughness
		// mix(r, min(1, r^4 + 2 x rc^4)^(1/4), w), x = 1 - min(coat IOR, 1 / coat IOR), rc the coat's roughness. Absent: glTF's
		// clearcoat, which leaves the base as it is.
		std::optional<std::array<double, 3>> dielectricF0UnderCoat;

		bool fuzz = false;
		double fuzzWeight = 0.0;
		TextureSlot fuzzWeightTexture;
		// A host whose maps pack colour and weight together (OP11.5b, Community Shaders' feature maps: rgb the colour, alpha the
		// weight). absentCoatColor and absentFuzzColor: what an absent colour slot reads in place of its canonical binding.
		// coatWeightInColorAlpha and fuzzWeightInColorAlpha: the weight reads the colour's file (its slot, channel 3), the weight
		// slot ignored, so one texture is one read and one binding whether present or a placeholder. A member with the map and
		// one without then share a family, the absent one binding the maximal with a neutral (white) placeholder. Structure.
		std::optional<TextureSlot> absentCoatColor, absentFuzzColor;
		bool coatWeightInColorAlpha = false, fuzzWeightInColorAlpha = false;
		std::array<double, 3> fuzzColor{ 1.0, 1.0, 1.0 };
		TextureSlot fuzzColorTexture;
		double fuzzRoughness = 0.5;
		TextureSlot fuzzRoughnessTexture;

		bool glint = false;
		double glintDensity = 1.0e6;
		double glintMicroRoughness = 0.02;
		double glintFilterWidth = 1.0;

		// OpenPBR's optical inputs (D161, D131's lowering), as the open_pbr_surface mapping lowers them (MaterialSurfaceShaders.cpp),
		// on the base closure. Each bool is structure; the values are call arguments. Not applied over a registered kind's base.
		// Anisotropy: OpenPBR's alpha_x = r^2 sqrt(2 / (1 + (1 - a)^2)) along the tangent turned by (cos, sin), alpha_y = (1 - a) alpha_x.
		bool anisotropy = false;
		double specularRoughnessAnisotropy = 0.0;
		std::array<double, 2> anisotropyRotationCosSin{ 1.0, 0.0 };
		// The thin film (thickness in nanometres).
		bool thinFilm = false;
		double thinFilmWeight = 0.0;
		double thinFilmThicknessNm = 500.0;
		double thinFilmIor = 1.4;
		// Subsurface: thin-walled (thinWalled), the DIFFUSE_TRANSMISSION extension (OpenPBR §7); else the volumetric SUBSURFACE
		// extension with the local fallback mix(base, colour, weight) as the diffuse. radius: subsurface_radius x _radius_scale.
		bool thinWalled = false;
		bool subsurface = false;
		double subsurfaceWeight = 0.0;
		std::array<double, 3> subsurfaceColor{ 0.8, 0.8, 0.8 };
		std::array<double, 3> subsurfaceRadius{ 1.0, 0.5, 0.25 };
		double subsurfaceAnisotropy = 0.0;
		// The subsurface colour times the base colour (its texture and the vertex colour included) with subsurfaceColorFromBase, and
		// times a present texture's rgb. Structure. Thin-walled (OP11.4b, a host's soft lighting as diffuse transmission) and
		// volumetric (OP11.5a, a skin's subsurface map: the local fallback's colour and the medium's).
		bool subsurfaceColorFromBase = false;
		TextureSlot subsurfaceColorTexture;
		// Specular transmission (SPECULAR_TRANSMISSION; OP10.9): weight x (1 - metalness), tinted by transmissionColor, dispersion
		// 20 x scale / Abbe number. Thick (not thin-walled, no volumetric subsurface: W232) adds an INTERIOR volume: with
		// transmissionVolume its absorption and scattering per metre (from transmission_color at transmission_depth, the tint
		// then white), else none.
		bool transmission = false;
		double transmissionWeight = 0.0;
		std::array<double, 3> transmissionColor{ 1.0, 1.0, 1.0 };
		double transmissionDispersion = 0.0;
		bool transmissionVolume = false;
		std::array<double, 3> transmissionAbsorption{ 0.0, 0.0, 0.0 };
		std::array<double, 3> transmissionScattering{ 0.0, 0.0, 0.0 };
		double transmissionAnisotropy = 0.0;

		// Parallax (stage 4b). A present texture marches its channels[0]: a height map, or the base colour's file with channel 3
		// for height from base alpha. Every texture in its UV set reads at the marched coordinate.
		TextureSlot heightTexture;
		double heightScale = 0.05; // the height range, in texture coordinates
		// Host-named per-sample scalars (br_external declarations, default 1; empty: 1). The scale input multiplies heightScale
		// (a host folds its on/off switch, a global scale and a distance fade into it). The steps input x in [0, 1] sets the
		// step cap max(4, ceil(16 x)).
		std::string parallaxScaleInput;
		std::string parallaxStepsInput;
		// Displacement (stage 4c): the height texture drives the displacement output instead (no parallax), mix(min, max,
		// saturate(h)) along the normal, in object units.
		bool displacement = false;
		double displacementMin = 0.0;
		double displacementMax = 0.0;
		// Host-named uniform (a br_external declaration, default 1; empty: 1) the displacement is multiplied by: a renderer's
		// displacement scale, a per-frame value, so the output is the final offset.
		std::string displacementScaleInput;
		bool heightUntransformed = false; // the height reads its UV set as stored, clamped to [0, 1] (no UV transform)

		// Object triplanar (stage 4d): every texture but the height (and an object-space normal map) reads by br_object_triplanar
		// at Pobject and Nobject, objectTexelDensity repeats per object unit; no parallax.
		bool objectTriplanar = false;
		double objectTexelDensity = 1.0;

		// A registered closure kind as the base (stage 4e): its schema's node ("br_external_diffuse"), empty for br_slab, and the
		// material's record parameters (MaterialDescription::extensionKind's), in EncodeRecord order.
		std::string kindNode;
		std::vector<double> kindParameters;

		AlphaMode alphaMode = AlphaMode::Opaque;
		double opacity = 1.0;
		bool coverageFromBaseAlpha = false; // the base colour texture's alpha (channels[3]) multiplies the coverage
		TextureSlot opacityTexture;         // channels[0] multiplies the coverage
		double alphaCutoff = 0.5;
		// A host-named value for the cutoff (a br_external declaration, default alphaCutoff), e.g. "instance.alpha_cutoff" for
		// one per instance; empty: the constant alphaCutoff.
		std::string alphaCutoffInput;
		bool twoSided = false;

		UvTransform uvTransform;
	};

	// The material: br_openpbr_surface built for these arguments' structure and called once with their values.
	MaterialGraph BuildOpenPBRSurface(const OpenPBRSurfaceArguments& arguments);

	// The function's coalescing family: the optional texture slots whose absence is an exact identity (a white texel times a
	// factor): base colour, metalness, roughness, emission, opacity and the coat and fuzz textures.
	FamilySpec OpenPBRSurfaceFamily();

	// The mapping BuildOpenPBRSurface applies to a D3D-space UV transform, in MaterialX space (v up): x' = a[0] x + a[1] y + a[2],
	// y' = a[3] x + a[4] y + a[5]. Exposed for tests.
	std::array<double, 6> MaterialXSpaceUvTransform(const UvTransform& transform);

	// --- glTF 2.0 through the library (Materials_Overhaul_Plan.md §11.5 OP9.5) ---
	//
	// A glTF material is one call of br_gltf_material, a function this builds for the material's structure (as br_openpbr_surface
	// is built), whose body reads the textures and calls brlib's glTF surface functions, written in MaterialX (brlib_ng.mtlx): the
	// base br_gltf_pbr_base (the core metallic-roughness model with KHR_materials_ior, KHR_materials_specular and
	// KHR_materials_emissive_strength), then one function per layer extension the material has: br_gltf_clearcoat
	// (KHR_materials_clearcoat) and br_gltf_sheen (KHR_materials_sheen). KHR_materials_unlit is br_gltf_unlit instead of the base.
	// The arguments are the material's source: the glTF scene cache stores them (Q2 (b)), and the importer fills them from the JSON.
	//   base       base_color = baseColorFactor.rgb x texel.rgb x COLOR_0 (white when absent); metallic = factor x texel.b and
	//              roughness = factor x texel.g of metallicRoughnessTexture (the channels a profile names otherwise); emissive =
	//              emissiveFactor x texel.rgb, times emissiveStrength in the function; F0 from ior, specularFactor and
	//              specularColorFactor in the function.
	//   normal     normalTexture decoded as br_openpbr_surface's NormalSlot (scale on x and y; a glTF map is OpenGL, which MaterialX's
	//              frame reads as stored, so invertGreen is false; two-channel maps rebuild z).
	//   clearcoat  clearcoatFactor x texel.r, clearcoatRoughnessFactor x texel.g, the geometric normal (clearcoatNormalTexture is not read).
	//   sheen      sheenColorFactor x texel.rgb, sheenRoughnessFactor x texel.a; the base's mapped normal unless there is a coat. The
	//              fuzz is weighted by max(colour) with its colour over that, so the base keeps 1 - max(colour) E (br_gltf_sheen).
	//   alpha      MASK and BLEND: coverage = baseColorFactor.a x texel.a; BLEND weighs the surface by it, MASK makes it the coverage
	//              output; alphaCutoff as for br_openpbr_surface.
	//   occlusion  mix(1, texel.r, occlusionStrength).
	//   glint      BR_materials_glint: the base slab's Glint variant, its lattice on the base colour's UV set (as br_openpbr_surface).
	//   kind       BR_materials_kind: the base is the registered kind's closure (its schema's Slab-role inputs take the base's values,
	//              as br_openpbr_surface's KindBase), built here, not by br_gltf_pbr_base.
	//   iridescence  KHR_materials_iridescence (OP9.5b): br_ext_thin_film over the base (before the coat and sheen, so it modulates
	//              the base's specular only, as the extension says).
	//   anisotropy KHR_materials_anisotropy (OP9.5b): br_ext_anisotropy over the base, its direction in world space from the
	//              tangent frame (tangent, bitangent) of the normal texture's UV set.
	//   procedurals  KHR_texture_procedurals (OP9.5c): a texture slot bound to a procedural graph's output (TextureSlot::procedural)
	//              reads that output, built into the body through the node table (MaterialProcedurals.h), as its texel; see
	//              Body::ProceduralTexel for the channel rule. The graph's nodes are structure; its numbers and files are arguments
	//              ("procedural<k>_<name>", ProceduralValueSink), so materials whose graphs differ in values alone share a program.
	// KHR_texture_transform is one affine map per material, as br_openpbr_surface's. Transmission and volume are recorded, not
	// rendered (no transmission closure yet). What is structure: which functions are called, which of the normal, occlusion,
	// iridescence and anisotropy textures are bound, every texture's UV set, channels and colour space, the alpha mode, glints,
	// the kind, and whether the material has iridescence or anisotropy (when their kinds are registered). Every number is
	// instance data; the optional texture slots of GltfMaterialFamily are family arguments.
	inline constexpr const char* kGltfMaterialFunction = "ND_br_gltf_material";
	inline constexpr const char* kGltfMaterialNode = "br_gltf_material";
	// Bumped with any change to the body BuildGltfMaterial builds (FamilySpec::version, CompileResult::functions).
	// 2: iridescence and anisotropy (OP9.5b). 3: KHR_texture_procedurals (OP9.5c). 4: a KHR_texture_transform per slot (CS2).
	// 5: the procedural graphs' values are parameters, their images and library functions (CS3).
	inline constexpr uint32_t kGltfMaterialVersion = 5;
	// The brlib functions the body calls (brlib_ng.mtlx).
	inline constexpr const char* kGltfPbrBaseFunction = "ND_br_gltf_pbr_base";
	inline constexpr const char* kGltfBaseInputsFunction = "ND_br_gltf_base_inputs";
	inline constexpr const char* kGltfUnlitFunction = "ND_br_gltf_unlit";
	inline constexpr const char* kGltfClearcoatFunction = "ND_br_gltf_clearcoat";
	inline constexpr const char* kGltfSheenFunction = "ND_br_gltf_sheen";

	struct GltfMaterialArguments {
		std::string name;

		std::array<double, 4> baseColorFactor{ 1.0, 1.0, 1.0, 1.0 };
		TextureSlot baseColorTexture; // sRGB; channels r, g, b, then alpha
		bool vertexColor = true;      // multiply the base colour by stream color0 (default white)
		double metallicFactor = 1.0;
		TextureSlot metallicTexture;  // metallicRoughnessTexture, channels[0] (blue)
		double roughnessFactor = 1.0;
		TextureSlot roughnessTexture; // metallicRoughnessTexture, channels[0] (green)
		NormalSlot normal;            // normalTexture; absent: the geometric normal
		TextureSlot occlusionTexture; // channels[0] (red)
		double occlusionStrength = 1.0;
		std::array<double, 3> emissiveFactor{ 0.0, 0.0, 0.0 };
		TextureSlot emissiveTexture;
		AlphaMode alphaMode = AlphaMode::Opaque;
		double alphaCutoff = 0.5;
		bool twoSided = false; // doubleSided, or the host's rule (BasicRenderer: also a base colour texture with alpha)
		// KHR_texture_transform is per slot (TextureSlot::transform): the graph reads each slot under its own; the proxy row,
		// which carries one affine map, takes the first present slot's (GltfProxyArguments).

		double emissiveStrength = 1.0; // KHR_materials_emissive_strength
		bool unlit = false;            // KHR_materials_unlit
		double ior = 1.5;              // KHR_materials_ior
		double specularFactor = 1.0;   // KHR_materials_specular
		std::array<double, 3> specularColorFactor{ 1.0, 1.0, 1.0 };

		bool clearcoat = false; // KHR_materials_clearcoat
		double clearcoatFactor = 0.0;
		TextureSlot clearcoatTexture;          // channels[0] (red)
		double clearcoatRoughnessFactor = 0.0;
		TextureSlot clearcoatRoughnessTexture; // channels[0] (green)

		bool sheen = false; // KHR_materials_sheen
		std::array<double, 3> sheenColorFactor{ 0.0, 0.0, 0.0 };
		TextureSlot sheenColorTexture;     // sRGB
		double sheenRoughnessFactor = 0.0;
		TextureSlot sheenRoughnessTexture; // channels[0] (alpha)

		// KHR_materials_iridescence (OP9.5b): a thin film on the base's specular, br_ext_thin_film (the THIN_FILM Fresnel
		// extension) with factor iridescenceFactor x iridescenceTexture.r, thickness mix(minimum, maximum,
		// iridescenceThicknessTexture.g) (the maximum without the texture), in nm, and the film's IOR. Rendered when the kind is
		// registered (GltfIridescenceAvailable); otherwise the base alone.
		bool iridescence = false;
		double iridescenceFactor = 0.0;
		TextureSlot iridescenceTexture;          // channels[0] (red)
		double iridescenceIor = 1.3;
		double iridescenceThicknessMinimum = 100.0;
		double iridescenceThicknessMaximum = 400.0;
		TextureSlot iridescenceThicknessTexture; // channels[0] (green)

		// KHR_materials_anisotropy (OP9.5b): the base's specular stretched along a tangent direction, br_ext_anisotropy (the
		// ANISOTROPY Frame extension): strength anisotropyStrength x anisotropyTexture.b; direction (cos r, sin r) of the rotation r
		// (radians, counter-clockwise from the tangent) turning the texture's direction (rg in [-1, 1]; (1, 0) without the texture),
		// in the tangent frame of the normal texture's UV set (the anisotropy texture's without one). The texture's direction is in its
		// own space: its KHR_texture_transform's rotation r turns it back into the frame (the direction's angle less r). Rendered when the kind is
		// registered (GltfAnisotropyAvailable); otherwise the base alone.
		bool anisotropy = false;
		double anisotropyStrength = 0.0;
		double anisotropyRotation = 0.0;
		TextureSlot anisotropyTexture; // channels r, g (direction) and b (strength), linear

		// KHR_materials_diffuse_transmission (OP10.5): the base's diffuse partly transmitted, Lambert across a thin surface,
		// br_ext_diffuse_transmission (the DIFFUSE_TRANSMISSION Interior extension, folded into the base's Slab closure): weight
		// diffuseTransmissionFactor x diffuseTransmissionTexture.a, colour diffuseTransmissionColorFactor x
		// diffuseTransmissionColorTexture.rgb (sRGB) times 1 - metallic (only the dielectric's diffuse transmits; the colour is not
		// the base colour's, as the extension states). Rendered when the kind is registered (DiffuseTransmissionAvailable).
		bool diffuseTransmission = false;
		double diffuseTransmissionFactor = 0.0;
		TextureSlot diffuseTransmissionTexture; // channels[0] (alpha)
		std::array<double, 3> diffuseTransmissionColorFactor{ 1.0, 1.0, 1.0 };
		TextureSlot diffuseTransmissionColorTexture; // sRGB

		// BR_materials_subsurface (OP10.6; the demo's fixtures, OP10 Q6): a volumetric subsurface on the base, br_ext_subsurface (the
		// SUBSURFACE Interior extension) with weight subsurfaceWeight x (1 - metallic), colour (the multiple-scattering albedo A),
		// radius (the mean free path per channel, metres) and anisotropy; the base colour becomes the local fallback,
		// mix(baseColor, colour, weight (1 - metallic)). Rendered when the kind is registered (SubsurfaceAvailable). No textures.
		bool subsurface = false;
		double subsurfaceWeight = 0.0;
		std::array<double, 3> subsurfaceColor{ 0.8, 0.8, 0.8 };
		std::array<double, 3> subsurfaceRadius{ 1.0, 0.5, 0.25 };
		double subsurfaceAnisotropy = 0.0;

		// KHR_materials_transmission and KHR_materials_volume (OP10.9): the base's dielectric transmits, br_ext_specular_transmission
		// (the SPECULAR_TRANSMISSION Interior extension, folded into the base's Slab closure) with weight transmissionFactor x
		// transmissionTexture.r x (1 - metallic) and the base colour as its tint; with a volume (thicknessFactor > 0) an INTERIOR
		// (br_ext_interior) with sigma_a = -ln(attenuationColor) / attenuationDistance makes it thick. KHR_materials_dispersion's
		// dispersion (20 / V_d) rides on the transmission. Rendered when the kinds are registered (SpecularTransmissionAvailable).
		// thicknessFactor and its texture are recorded, not read: the path tracer has the geometry, raster takes the depth behind.
		bool transmission = false;
		double transmissionFactor = 0.0;
		TextureSlot transmissionTexture; // channels[0] (red)
		std::array<double, 3> attenuationColor{ 1.0, 1.0, 1.0 };
		double attenuationDistance = 0.0; // 0: none (infinite)
		bool thinWalled = true;
		double thicknessFactor = 0.0;
		double dispersion = 0.0;

		bool glint = false; // BR_materials_glint
		double glintDensity = 1.0e6;
		double glintMicroRoughness = 0.02;
		double glintFilterWidth = 1.0;

		// BR_materials_kind: a registered closure kind's name (its SLAB_CLOSURE_KIND_ suffix, as slab::FindClosureKind takes it),
		// empty for none, and its record parameters in EncodeRecord order. Resolved when the graph is built (GltfKindSchemaNode).
		std::string kindName;
		std::vector<double> kindParameters;

		// KHR_texture_procedurals: the graphs this material's slots read (TextureSlot::procedural indexes them). The importer copies
		// the ones the material uses from the file's procedurals array.
		std::vector<ProceduralGraph> procedurals;
	};

	// Every texture slot of the arguments, for code that rebinds them (the importer's realizer, the scene cache).
	std::vector<TextureSlot*> GltfTextureSlots(GltfMaterialArguments& arguments);
	// Every texture the arguments name, once each: the present slots' files, and the files the procedural graphs' nodes read.
	std::vector<std::string> GltfTextureFiles(const GltfMaterialArguments& arguments);

	// Whether br_gltf_material renders KHR_materials_iridescence and KHR_materials_anisotropy: their extension kinds' nodes are
	// registered (materials::RegisterGltfExtensionKinds). Without them those arguments build no node and the base renders alone.
	bool GltfIridescenceAvailable();
	bool GltfAnisotropyAvailable();
	// Whether the F82 Fresnel extension's node (br_ext_f82, OP10.2) is registered (materials::RegisterBuiltInExtensionKinds): a
	// metal's edge tint (OpenPBR specular_color) builds it, else the metal keeps Schlick's edge.
	bool F82Available();
	// Whether the DIFFUSE_TRANSMISSION Interior extension's node (br_ext_diffuse_transmission, OP10.5) is registered
	// (materials::RegisterBuiltInExtensionKinds): KHR_materials_diffuse_transmission, OpenPBR's thin-walled subsurface and
	// standard_surface's thin-walled subsurface build it; otherwise the surface's diffuse reflects all of it.
	bool DiffuseTransmissionAvailable();
	// Whether SPECULAR_TRANSMISSION's node (br_ext_specular_transmission, OP10.9) is registered, and INTERIOR's (br_ext_interior).
	bool SpecularTransmissionAvailable();
	bool InteriorAvailable();
	// Whether the SUBSURFACE Interior extension's node (br_ext_subsurface, OP10.6) is registered (materials::
	// RegisterBuiltInExtensionKinds): OpenPBR's and standard_surface's volumetric subsurface and BR_materials_subsurface build it with
	// their local fallback (the diffuse albedo's mix); otherwise the base renders alone.
	bool SubsurfaceAvailable();

	// The schema node of the kind a glTF material names, when the kind is registered and its schema states the base as the
	// kind's own record does (every Slab-role input the base sets, glint inputs for a glint, and the record the schema's inputs
	// make encoding as the parameters do); empty otherwise, and the base renders as its slab, as an unknown kind does.
	std::string GltfKindSchemaNode(const GltfMaterialArguments& arguments);

	// The material: br_gltf_material built for these arguments' structure and called once with their values.
	MaterialGraph BuildGltfMaterial(const GltfMaterialArguments& arguments);

	// The family of br_gltf_material: the optional texture slots whose absence is an exact identity (a white texel times a
	// factor): base colour, metallic, roughness, emissive and the clearcoat and sheen textures.
	FamilySpec GltfMaterialFamily();

	// KHR_texture_transform as the affine map br_openpbr_surface and br_gltf_material apply.
	UvTransform GltfUvTransform(const GltfTextureTransform& transform);

	// br_openpbr_surface's arguments with the same base, normal, alpha, occlusion, glint and kind as a glTF material (a host's
	// stand-in program while the material's own compiles; the coat and the sheen as OpenPBR's coat and fuzz). br_openpbr_surface reads
	// files only: a slot bound to a KHR_texture_procedurals output is absent in the proxy. With the host's `providers`, its factor is
	// then the material's evaluated mean (EvaluateProxyArguments); without, the factor alone.
	OpenPBRSurfaceArguments GltfProxyArguments(const GltfMaterialArguments& arguments, const ProviderRegistry* providers = nullptr);

	// br_openpbr_surface's arguments for a material known by its graph alone (a document's, a network's), as constants: the surface
	// evaluated by the reference at a few texture coordinates (texture set 0 over the unit square, every texel mid grey, every other
	// host value its default), its closures averaged by weight into the base, a coat (the medium slabs of covers) and a fuzz, and the
	// graph's alpha mode, cutoff and sides. The default arguments with those three for a surface that does not evaluate.
	OpenPBRSurfaceArguments EvaluateProxyArguments(const MaterialGraph& graph, const ProviderRegistry& providers);

} // namespace slab::mg::library
