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
//
// What is structure: which closures exist, which textures are bound for normal and occlusion, every texture's UV set, channels
// and colour space, the alpha mode, glints. What is instance data: every number. Bound textures of the optional slots
// (OpenPBRSurfaceFamily) are family arguments: an absent one specialises the program and coalesces onto the maximal one.
// An absent slot reads its canonical binding (UV set 0; the glTF packing: metalness blue, roughness green, sheen roughness
// alpha, other scalars red; colour slots sRGB). Members whose bound slots match that share one family; others form their own.

#include <array>
#include <cstdint>
#include <string>

#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialGraph.h"

namespace slab::mg::library {

	inline constexpr const char* kOpenPBRSurfaceFunction = "ND_br_openpbr_surface";
	inline constexpr const char* kOpenPBRSurfaceNode = "br_openpbr_surface";
	// Bumped with any change to the function's body: it enters FamilySpec and the inlined-function list (CompileResult::functions).
	inline constexpr uint32_t kOpenPBRSurfaceVersion = 1;

	// One texture read. An empty file is an absent texture.
	struct TextureSlot {
		std::string file;
		ColorSpace colorSpace = ColorSpace::Data;
		// Which texel channel feeds each component the slot reads (colour slots read 3, scalar slots read channels[0]).
		std::array<uint8_t, 4> channels{ 0, 1, 2, 3 };
		uint32_t uvSet = 0;
		bool Present() const { return !file.empty(); }
	};

	struct NormalSlot {
		TextureSlot texture; // channels[0..2] select x, y, z
		bool objectSpace = false;   // an object-space map: transformnormal from object to world, no tangent frame
		bool reconstructZ = false;  // two-channel map: z = sqrt(1 - x^2 - y^2)
		bool invertGreen = false;   // the decoded y is negated (OpenGL convention)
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
		double metalness = 0.0;
		TextureSlot metalnessTexture;
		double roughness = 0.5;
		TextureSlot roughnessTexture;
		double diffuseRoughness = 0.0;
		std::array<double, 3> dielectricF0{ 0.04, 0.04, 0.04 };
		double metalF0Scale = 1.0;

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

		bool fuzz = false;
		double fuzzWeight = 0.0;
		TextureSlot fuzzWeightTexture;
		std::array<double, 3> fuzzColor{ 1.0, 1.0, 1.0 };
		TextureSlot fuzzColorTexture;
		double fuzzRoughness = 0.5;
		TextureSlot fuzzRoughnessTexture;

		bool glint = false;
		double glintDensity = 1.0e6;
		double glintMicroRoughness = 0.02;
		double glintFilterWidth = 1.0;

		AlphaMode alphaMode = AlphaMode::Opaque;
		double opacity = 1.0;
		bool coverageFromBaseAlpha = false; // the base colour texture's alpha (channels[3]) multiplies the coverage
		TextureSlot opacityTexture;         // channels[0] multiplies the coverage
		double alphaCutoff = 0.5;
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

} // namespace slab::mg::library
