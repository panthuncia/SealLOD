#ifndef MATERIALS_HOST_ROOT_CONSTANTS_H
#define MATERIALS_HOST_ROOT_CONSTANTS_H

// The program host's root constants in the material evaluation passes (Integrations/Materials/Evaluation), beside the module
// classification's (ORGMaterials/RootConstants/materialClassifyRootConstants.h) and CLod's fetch and resolve constants
// (ORGClusterLOD/RootConstants/clodFetchRootConstants.h, clodMaterialResolveRootConstants.h). BrMaterialEvaluation.cpp static_asserts
// that the four ranges do not overlap. Shared by C++ and HLSL; visUtilRootConstants.h includes it.
#ifdef __cplusplus
#include <cstdint>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
using enum org::modules::abi::MiscUintRootConstant;
#endif

// The fixed voxel fallback bin (MaterialBinKeys.h) the binning passes list voxel content without a live program under
// (clodHostMaterial.hlsli).
#define VISBUF_VOXEL_MATERIAL_BIN_INDEX UintRootConstant12
// A Reyes patch of the terrain program (TerrainHost/terrain_material_nodes.hlsli): the blend of the terrain's coarser normal
// into the patch's normal, as float bits, and the mip bias of that normal (BrTerrain.h's terrainReyesNormal* settings).
#define MATERIALS_HOST_REYES_TERRAIN_NORMAL_BLEND_AS_UINT UintRootConstant14
#define MATERIALS_HOST_REYES_TERRAIN_NORMAL_MIP_BIAS UintRootConstant15
// The rows of the program bindings (the row records, Builtin::MaterialPrograms::RowRecords), 0 when no material is bound to a compiled program
// (materials_classify.hlsli).
#define MATERIALS_HOST_PROGRAM_BINDING_ROWS UintRootConstant18
// The reflection hit buffer of the ray hit classification and of a program's ray hit variant (RayTracedReflectionsPass.h's hit
// buffer; materials_classify.hlsli, materials_surface.hlsli, materials_program_pixel.hlsli).
#define MATERIALS_HOST_RAY_HITS_BUFFER UintRootConstant19

#ifdef __cplusplus
// The slots the host sets in the passes it shares with the module and CLod (BrMaterialEvaluation.cpp's static_assert).
inline constexpr std::uint32_t kMaterialsHostRootConstantMask =
	(1u << VISBUF_VOXEL_MATERIAL_BIN_INDEX) | (1u << MATERIALS_HOST_REYES_TERRAIN_NORMAL_BLEND_AS_UINT)
	| (1u << MATERIALS_HOST_REYES_TERRAIN_NORMAL_MIP_BIAS) | (1u << MATERIALS_HOST_PROGRAM_BINDING_ROWS) | (1u << MATERIALS_HOST_RAY_HITS_BUFFER);
#endif

#endif // MATERIALS_HOST_ROOT_CONSTANTS_H
