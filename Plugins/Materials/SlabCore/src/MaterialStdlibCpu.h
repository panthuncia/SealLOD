#pragma once

// CPU twins of the MaterialX genglsl function bodies the material reference evaluates (MaterialReference.cpp): hand ports
// at float32, as the language reference §2.2 rule 4 and §2.5 ask of imported functions (their arithmetic is MaterialX's,
// unchanged). Sources: ThirdParty/MaterialX/libraries/stdlib/genglsl (lib/mx_noise.glsl, lib/mx_hsv.glsl, lib/mx_flake.glsl,
// the node files) and pbrlib/genglsl (mx_blackbody, mx_artistic_ior, mx_roughness_*, mx_chiang_hair_bsdf's helpers).
// Provisional: OP3's MaterialsNodeImport generates the twins from the same sources, and these then go.
// GLSL matrix products are written out per MaterialX's column-major constructors.

#include <array>
#include <cstdint>

namespace slab::mg::cpu {

	using F2 = std::array<float, 2>;
	using F3 = std::array<float, 3>;
	using F4 = std::array<float, 4>;

	// mx_noise.glsl
	uint32_t HashInt(int32_t x);
	uint32_t HashInt(int32_t x, int32_t y);
	uint32_t HashInt(int32_t x, int32_t y, int32_t z);
	uint32_t HashInt(int32_t x, int32_t y, int32_t z, int32_t w);
	float BitsTo01(uint32_t bits);
	float PerlinFloat(F2 p);
	float PerlinFloat(F3 p);
	F3 PerlinVec3(F2 p);
	F3 PerlinVec3(F3 p);
	float CellFloat(float p);
	float CellFloat(F2 p);
	float CellFloat(F3 p);
	float CellFloat(F4 p);
	F3 CellVec3(F2 p);
	F3 CellVec3(F3 p);
	F3 CellVec3(F4 p);
	float FractalFloat(F2 p, int32_t octaves, float lacunarity, float diminish);
	float FractalFloat(F3 p, int32_t octaves, float lacunarity, float diminish);
	F3 FractalVec3(F2 p, int32_t octaves, float lacunarity, float diminish);
	F3 FractalVec3(F3 p, int32_t octaves, float lacunarity, float diminish);
	// Worley distances (style 0) or cell values (style 1); `count` of the three nearest are meaningful (1, 2 or 3).
	F3 Worley(F2 p, float jitter, int32_t style, int32_t metric, uint32_t count);
	F3 Worley(F3 p, float jitter, int32_t style, int32_t metric, uint32_t count);

	// mx_hsv.glsl
	F3 HsvToRgb(F3 hsv);
	F3 RgbToHsv(F3 rgb);

	// Node files.
	float Burn(float fg, float bg, float mix);
	float Dodge(float fg, float bg, float mix);
	F4 Disjointover(F4 fg, F4 bg, float mix);
	F2 Rotate2d(F2 in, float degrees);
	F3 Rotate3d(F3 in, float degrees, F3 axis);
	F3 Normalmap(F3 value, F2 scale, F3 n, F3 t, F3 b);
	float Smoothstep(float x, float low, float high); // mx_smoothstep_float

	struct Flake {
		int32_t id = 0;
		float rand = 0.0f;
		float presence = 0.0f;
		F3 normal{};
	};
	Flake FlakeAt(float size, float roughness, float coverage, F3 position, F3 normal, F3 tangent, F3 bitangent);

	// pbrlib
	F3 Blackbody(float kelvin);
	void ArtisticIor(F3 reflectivity, F3 edgeColor, F3& ior, F3& extinction);
	F2 RoughnessAnisotropy(float roughness, float anisotropy);
	F2 RoughnessDual(F2 roughness);
	F3 DeonHairAbsorptionFromMelanin(float concentration, float redness, F3 eumelanin, F3 pheomelanin);
	F3 ChiangHairAbsorptionFromColor(F3 color, float betaN);
	void ChiangHairRoughness(float longitudinal, float azimuthal, float scaleTT, float scaleTRT, F2& r, F2& tt, F2& trt);

} // namespace slab::mg::cpu
