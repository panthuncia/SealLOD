#pragma once

#include <cstdint>

#include <ORGMaterials/Graph/MaterialRuntimeGates.h>

// Material evaluation bins (docs/material/Materials_Cutover.md stage 14f). The material classification lists every visible
// pixel under a bin, and the evaluation runs one pipeline per bin. A bin's key names what that pipeline evaluates: a program's
// bin, kMaterialProgramBinFlag, the program's index in its table in the low 32 bits, and a host geometry variant (Reyes patches
// or voxels) or none. The ray hit variant reuses the program's bin (stage 7). Terrain is a program like any other since OP7.2.
// A bin is a slot in the material bin registry (MaterialBinRegistry). Program bins take slots as programs bind and give them
// back as programs retire. The host bins below have fixed slots, which the classification names directly
// (clodHostMaterial.hlsli); none of them is evaluated.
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
	// Evaluation dimensions a program bin's pipeline adds when it is dispatched; they are not bins. Only a program whose binding
	// has a host debug node (MaterialProgramBinding::hostEvaluationDebug: the terrain's) takes them: a debug output type (its
	// debug views: TerrainHost/terrain_material_nodes.hlsli BR_MATERIALS_HOST_DEBUG_VIEWS) and the RVT telemetry debug switch
	// (TERRAIN_RVT_TELEMETRY).
	inline constexpr MaterialBinKey kMaterialProgramHostDebugViews = 1ull << 59;
	inline constexpr MaterialBinKey kMaterialProgramHostRvtTelemetry = 1ull << 58;
	// A program's gate variant bin (D193 (b)): the program's instances whose constants close the gates in bits 32-47 (SlabCore's
	// ClosedGateMask: the generated code skips those layers), listed apart so that one dispatch never mixes code paths. It runs
	// the program's own pipeline: the gate bits are not shader dimensions (MaterialProgramShaderKey drops them). The program's bin
	// (no gate bits) holds the instances that close none.
	inline constexpr MaterialBinKey kMaterialProgramGateVariant = 1ull << 57;
	inline constexpr unsigned kMaterialProgramGateShift = 32u;
	inline constexpr MaterialBinKey kMaterialProgramGateMask = 0xFFFFull << kMaterialProgramGateShift;
	static_assert(kMaterialProgramGateMask >> kMaterialProgramGateShift == (MaterialBinKey(1) << org::materials::graph::kMaxRuntimeGates) - 1u,
				  "the gate bits hold every gate a program has (SlabCore's kMaxRuntimeGates)");
	inline constexpr MaterialBinKey MaterialProgramGateBinKey(MaterialBinKey programKey, std::uint32_t closedGates) {
		return closedGates == 0u ? programKey
			: programKey | kMaterialProgramGateVariant | ((MaterialBinKey(closedGates) << kMaterialProgramGateShift) & kMaterialProgramGateMask);
	}
	// The key of the pipeline a bin runs: its key without the gate variant's bits.
	inline constexpr MaterialBinKey MaterialProgramShaderKey(MaterialBinKey key) {
		return key & ~(kMaterialProgramGateVariant | kMaterialProgramGateMask);
	}

	inline constexpr bool IsMaterialProgramBinKey(MaterialBinKey key) { return (key & kMaterialProgramBinFlag) != 0u; }

	// The host bins' fixed slots. Slot 0 lists pixels whose material has no live program; it is never evaluated, so those pixels
	// draw nothing (the old-path counters count them). The voxel and Reyes fallbacks list voxels and Reyes patches whose program
	// has no live variant for them, likewise never evaluated. Bin slots are per process: nothing stores them.
	inline constexpr std::uint32_t kMaterialBinNone = 0u;
	inline constexpr std::uint32_t kMaterialBinVoxelFallback = 1u;
	inline constexpr std::uint32_t kMaterialBinReyesFallback = 2u;
	inline constexpr std::uint32_t kMaterialFirstProgramBin = 3u;

} // namespace br::render
