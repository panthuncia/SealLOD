#pragma once

#include <BasicRenderer/Pipeline/RenderPhase.h>

#include <cstddef>
#include <cstdint>
#include <functional>

enum MaterialCompileFlags : uint64_t {
	MaterialCompileNone = 0,
	MaterialCompileBlend = 1ull << 0,
	MaterialCompileAlphaTest = 1ull << 1,
	MaterialCompileDoubleSided = 1ull << 2,
	MaterialCompileBaseColorTexture = 1ull << 3,
	MaterialCompileNormalMap = 1ull << 4,
	MaterialCompileMetallicTexture = 1ull << 5,
	MaterialCompileRoughnessTexture = 1ull << 6,
	MaterialCompileAOTexture = 1ull << 7,
	MaterialCompileEmissiveTexture = 1ull << 8,
	MaterialCompileParallax = 1ull << 9,
	MaterialCompileGeometricDisplacement = 1ull << 10,
	MaterialCompileOpacityTexture = 1ull << 11,
	MaterialCompileOpenPBRCoatColorTexture = 1ull << 12,
	MaterialCompileOpenPBRCoatWeightTexture = 1ull << 13,
	MaterialCompileOpenPBRCoatRoughnessTexture = 1ull << 14,
	MaterialCompileOpenPBRFuzzColorTexture = 1ull << 15,
	MaterialCompileOpenPBRFuzzWeightTexture = 1ull << 16,
	MaterialCompileOpenPBRFuzzRoughnessTexture = 1ull << 17,
	MaterialCompileVoxel = 1ull << 18,
	MaterialCompileTextureStreaming = 1ull << 19,
	MaterialCompileHeightFromBaseAlpha = 1ull << 20,
	MaterialCompileTerrain = 1ull << 21,
	MaterialCompileClodReyesPatch = 1ull << 22,
	MaterialCompileClodVertexColor = 1ull << 23,
	MaterialCompileClodSkinning = 1ull << 24,
	MaterialCompileTerrainRvtTelemetry = 1ull << 25,
	MaterialCompileMaterialEvalColorOnly = 1ull << 26,
	MaterialCompileObjectTriplanar = 1ull << 27, // Object triplanar stochastic sampling (UsesObjectTriplanarStochastic).
	MaterialCompileMultipleUvSets = 1ull << 28, // Textures on more than one UV set (SamplesMultipleUvSets).
	MaterialCompileObjectSpaceNormalMap = 1ull << 29, // A model-space normal map (UsesObjectSpaceNormalMap).
	// Bit 30 is free (it selected the slab lighting path before every material was a slab, P5b.4).
	// Bits 31-33: the slab program template (slab::ProgramTemplate; docs/material P3.2), never 0 on a material. A small
	// field rather than a bit per feature, so the shader key grows by templates, not by authored topologies.
	MaterialCompileSlabTemplateMask = 7ull << 31,
};

inline constexpr uint32_t kMaterialCompileSlabTemplateShift = 31;

inline MaterialCompileFlags WithMaterialSlabTemplate(MaterialCompileFlags flags, uint32_t programTemplate) {
	const uint64_t field = (static_cast<uint64_t>(programTemplate) << kMaterialCompileSlabTemplateShift) & MaterialCompileSlabTemplateMask;
	return static_cast<MaterialCompileFlags>((static_cast<uint64_t>(flags) & ~static_cast<uint64_t>(MaterialCompileSlabTemplateMask)) | field);
}

inline uint32_t GetMaterialSlabTemplate(MaterialCompileFlags flags) {
	return static_cast<uint32_t>((static_cast<uint64_t>(flags) & MaterialCompileSlabTemplateMask) >> kMaterialCompileSlabTemplateShift);
}

inline MaterialCompileFlags operator|=(MaterialCompileFlags& a, MaterialCompileFlags b) {
	a = static_cast<MaterialCompileFlags>(static_cast<uint64_t>(a) | static_cast<uint64_t>(b));
	return a;
}

// A compile-flag value is a geometry variant combined with material features. The two halves partition the bits, so the
// combined value (what PSO keys, permutation tables and compile-flag slots use) is their bitwise or, unchanged by the split.
//
// The geometry variant is what the CLod geometry says about a surface: voxel clusters, Reyes patches, decoded vertex colours
// and skinning (CLod's geometry feature mask, clod/clodMaterialSlot.hlsli). Material features are everything else: what the
// material's technique asks for, plus the evaluation dimensions the renderer adds per pass (MaterialEvalColorOnly,
// TerrainRvtTelemetry). A technique may itself carry a geometry bit (a voxel material's technique carries
// MaterialCompileVoxel), so the halves are split from a combined value rather than assumed to come from separate sources.
inline constexpr uint64_t kMaterialCompileGeometryVariantMask =
	MaterialCompileVoxel |
	MaterialCompileClodReyesPatch |
	MaterialCompileClodVertexColor |
	MaterialCompileClodSkinning;
// Every bit not in the geometry variant is a material feature, so a new MaterialCompileFlags bit is a material feature unless
// it is added to kMaterialCompileGeometryVariantMask.
inline constexpr uint64_t kMaterialCompileMaterialFeaturesMask = ~kMaterialCompileGeometryVariantMask;

inline constexpr MaterialCompileFlags GetMaterialCompileGeometryVariant(MaterialCompileFlags flags) {
	return static_cast<MaterialCompileFlags>(static_cast<uint64_t>(flags) & kMaterialCompileGeometryVariantMask);
}

inline constexpr MaterialCompileFlags GetMaterialCompileMaterialFeatures(MaterialCompileFlags flags) {
	return static_cast<MaterialCompileFlags>(static_cast<uint64_t>(flags) & kMaterialCompileMaterialFeaturesMask);
}

// The combined compile-flag value: GetMaterialCompileMaterialFeatures(f) and GetMaterialCompileGeometryVariant(f) compose
// back to f for every f.
inline constexpr MaterialCompileFlags ComposeMaterialCompileFlags(MaterialCompileFlags materialFeatures, MaterialCompileFlags geometryVariant) {
	return static_cast<MaterialCompileFlags>(static_cast<uint64_t>(materialFeatures) | static_cast<uint64_t>(geometryVariant));
}

struct DrawWorkloadKey {
    MaterialCompileFlags compileFlags = MaterialCompileFlags::MaterialCompileNone;
    RenderPhase renderPhase;
    bool clodOnly = false;
    bool skinnedShadowCaster = false;

    bool operator==(const DrawWorkloadKey& other) const noexcept {
        return compileFlags == other.compileFlags
            && renderPhase == other.renderPhase
            && clodOnly == other.clodOnly
            && skinnedShadowCaster == other.skinnedShadowCaster;
    }

    struct Hasher {
        size_t operator()(const DrawWorkloadKey& key) const noexcept {
            size_t seed = std::hash<uint64_t>()(static_cast<uint64_t>(key.compileFlags));
            seed ^= RenderPhase::Hasher{}(key.renderPhase) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
            seed ^= std::hash<bool>()(key.clodOnly) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
            seed ^= std::hash<bool>()(key.skinnedShadowCaster) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
            return seed;
        }
    };
};
