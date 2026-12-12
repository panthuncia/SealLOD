#pragma once

#include <cstdint>
#include <vector>

// Per-material flags for rasterization
enum MaterialRasterFlags : uint32_t {
	MaterialRasterFlagsNone = 0,
	MaterialRasterFlagsAlphaTest = 1 << 0,
	MaterialRasterFlagsDoubleSided = 1 << 1,
	MaterialRasterFlagsGeometricDisplacement = 1 << 2,
	MaterialRasterFlagsSkinned = 1 << 3,
	// A programmable coverage's bucket (Materials_Overhaul_Plan.md OP6.3b): with MaterialRasterFlagsAlphaTest and the program's
	// slot below, every raster tests coverage with the program (BrMaterialProgramCoverageFlags).
	MaterialRasterFlagsCoverageProgram = 1 << 4,
	// Bits 5-21 are free: they keyed the fixed forward path's UV sets and vertex colour (Materials_Cutover.md stage 6c), its
	// metal lobe (P5b.4) and its OpenPBR lobes (gone with the fixed buckets' AVBOIT pipelines, stage 14f).
	// A program's bucket: its slot, the program table's index + 1. Without MaterialRasterFlagsCoverageProgram, a blended
	// program's forward bucket (docs/material/Materials_Cutover.md stage 6). 0: a material's own bucket, which the transparent
	// rasters skip (CLodRasterBucketTraitNoTransparentSurface).
	MaterialRasterFlagsForwardProgramMask = 0x3ffu << 22,
};

inline constexpr uint32_t kMaterialRasterForwardProgramShift = 22u;
inline constexpr uint32_t kMaterialRasterMaxForwardProgramSlot = 0x3ffu;

inline constexpr MaterialRasterFlags WithForwardProgram(MaterialRasterFlags flags, uint32_t slot) {
	return static_cast<MaterialRasterFlags>((static_cast<uint32_t>(flags) & ~static_cast<uint32_t>(MaterialRasterFlagsForwardProgramMask)) |
		((slot & kMaterialRasterMaxForwardProgramSlot) << kMaterialRasterForwardProgramShift));
}

inline constexpr uint32_t GetForwardProgram(MaterialRasterFlags flags) {
	return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(MaterialRasterFlagsForwardProgramMask)) >> kMaterialRasterForwardProgramShift;
}

// operators
inline MaterialRasterFlags operator|(MaterialRasterFlags a, MaterialRasterFlags b) {
	return static_cast<MaterialRasterFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

inline MaterialRasterFlags operator|=(MaterialRasterFlags& a, MaterialRasterFlags b) {
	a = static_cast<MaterialRasterFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
	return a;
}
