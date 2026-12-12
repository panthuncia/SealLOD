#ifndef MATERIALS_HOST_ROOT_CONSTANTS_H
#define MATERIALS_HOST_ROOT_CONSTANTS_H

// The program host's root constants in the material evaluation passes (Integrations/Materials/Evaluation), beside the module
// classification's (Materials/RootConstants/materialClassifyRootConstants.h) and CLod's fetch and resolve constants
// (CLod/RootConstants/clodFetchRootConstants.h, clodMaterialResolveRootConstants.h). BrMaterialEvaluation.cpp static_asserts
// that the four ranges do not overlap. Shared by C++ and HLSL; visUtilRootConstants.h includes it.
#ifdef __cplusplus
#include <cstdint>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
using enum org::modules::abi::MiscUintRootConstant;
#endif

// The fixed voxel fallback bin (MaterialBinKeys.h) the binning passes list voxel content without a live program under
// (clodHostMaterial.hlsli).
#define VISBUF_VOXEL_MATERIAL_BIN_INDEX UintRootConstant12
// The rows of the program bindings (the row records, Builtin::MaterialPrograms::RowRecords), 0 when no material is bound to a compiled program
// (materials_classify.hlsli).
#define MATERIALS_HOST_PROGRAM_BINDING_ROWS UintRootConstant18
// The reflection hit buffer of the ray hit classification and of a program's ray hit variant (RayTracedReflectionsPass.h's hit
// buffer; materials_classify.hlsli, materials_surface.hlsli, materials_program_pixel.hlsli).
#define MATERIALS_HOST_RAY_HITS_BUFFER UintRootConstant19

// The terrain region classification passes (TerrainRegionMaterialEvaluationPasses.h; VisUtil.hlsl, materialPrefixSum.hlsl) are
// the host's alone: no module or CLod constants share them, so their slots are not in the mask below.
#define MATERIALS_TERRAIN_REGION_COUNT UintRootConstant0       // the region bins: reset, block scan, block offsets, command build
#define MATERIALS_TERRAIN_REGION_BLOCK_COUNT UintRootConstant1 // block offsets: the scan's blocks
#define MATERIALS_TERRAIN_REGION_RANGE_SET UintRootConstant0   // histogram and pixel list (indirect over a material range): the set
#define MATERIALS_TERRAIN_REGION_COMMAND_SET UintRootConstant1 // command build: the terrain set, beside the region count

#ifdef __cplusplus
// The slots the host sets in the passes it shares with the module and CLod (BrMaterialEvaluation.cpp's static_assert).
inline constexpr std::uint32_t kMaterialsHostRootConstantMask =
	(1u << VISBUF_VOXEL_MATERIAL_BIN_INDEX) | (1u << MATERIALS_HOST_PROGRAM_BINDING_ROWS) | (1u << MATERIALS_HOST_RAY_HITS_BUFFER);
#endif

#endif // MATERIALS_HOST_ROOT_CONSTANTS_H
