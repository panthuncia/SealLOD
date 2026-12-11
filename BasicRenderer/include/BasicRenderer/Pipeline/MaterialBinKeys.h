#pragma once

#include <array>
#include <cstdint>

// Material evaluation bins (docs/material/Materials_Cutover.md stage 14f). The material classification lists every visible
// pixel under a bin, and the evaluation runs one pipeline per bin. A bin's key names what that pipeline evaluates:
// - a program's bin: kMaterialProgramBinFlag, the program's index in its table in the low 32 bits, and a host geometry variant
//   (Reyes patches or voxels) or none. The ray hit variant reuses the program's bin (stage 7).
// - terrain's bins, one per geometry (triangles and Reyes patches). Terrain evaluates outside programs until OP7.
// A bin is a slot in the material bin registry (MaterialBinRegistry). Program bins take slots as programs bind and give them
// back as programs retire. The host bins below have fixed slots, which the classification names directly
// (clodHostMaterial.hlsli).
namespace br::render {

	using MaterialBinKey = std::uint64_t;

	// A program's bin; the low 32 bits are the program's index in the table.
	inline constexpr MaterialBinKey kMaterialProgramBinFlag = 1ull << 63;
	// A bin key's host geometry variant bits (stage 3f): Reyes patches and voxels.
	inline constexpr MaterialBinKey kMaterialProgramReyesPatchGeometry = 1ull << 62;
	inline constexpr MaterialBinKey kMaterialProgramVoxelGeometry = 1ull << 61;
	// A program's ray hit variant (stage 7): the program's evaluation over reflection ray hits (PSO_CLOD_RAY_HIT). It runs in the
	// hit classification's bins, which reuse the program's bin index, so it has no bin of its own.
	inline constexpr MaterialBinKey kMaterialProgramRayHitGeometry = 1ull << 60;
	// Terrain's evaluation (PSO_TERRAIN); with kMaterialProgramReyesPatchGeometry, of its Reyes patches.
	inline constexpr MaterialBinKey kMaterialTerrainBinFlag = 1ull << 59;
	inline constexpr MaterialBinKey kMaterialTerrainKey = kMaterialTerrainBinFlag;
	inline constexpr MaterialBinKey kMaterialTerrainReyesKey = kMaterialTerrainBinFlag | kMaterialProgramReyesPatchGeometry;
	// Evaluation dimensions a terrain bin's pipeline adds when it is dispatched; they are not bins. Colour-only output (the
	// colour debug views) and the RVT telemetry debug.
	inline constexpr MaterialBinKey kMaterialEvalColorOnly = 1ull << 58;
	inline constexpr MaterialBinKey kMaterialEvalTerrainRvtTelemetry = 1ull << 57;

	inline constexpr bool IsMaterialProgramBinKey(MaterialBinKey key) { return (key & kMaterialProgramBinFlag) != 0u; }
	inline constexpr bool IsMaterialTerrainBinKey(MaterialBinKey key) { return (key & kMaterialTerrainBinFlag) != 0u; }

	// The host bins' fixed slots. Slot 0 lists content pixels whose material has no live program; it is never evaluated, so
	// those pixels draw nothing (the old-path counters count them). The voxel and Reyes fallbacks list voxels and Reyes patches
	// whose program has no live variant for them, likewise never evaluated.
	inline constexpr std::uint32_t kMaterialBinNone = 0u;
	inline constexpr std::uint32_t kMaterialBinTerrain = 1u;
	inline constexpr std::uint32_t kMaterialBinTerrainReyes = 2u;
	inline constexpr std::uint32_t kMaterialBinVoxelFallback = 3u;
	inline constexpr std::uint32_t kMaterialBinReyesFallback = 4u;
	inline constexpr std::uint32_t kMaterialFirstProgramBin = 5u;

	// Every terrain evaluation pipeline a launch can dispatch with its debug options off: the fixed list the preprocess warms.
	inline constexpr std::array<MaterialBinKey, 4> kMaterialTerrainEvaluationKeys = {
		kMaterialTerrainKey,
		kMaterialTerrainKey | kMaterialEvalColorOnly,
		kMaterialTerrainReyesKey,
		kMaterialTerrainReyesKey | kMaterialEvalColorOnly,
	};

} // namespace br::render
