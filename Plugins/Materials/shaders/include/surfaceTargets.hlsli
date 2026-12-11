#ifndef MATERIALS_SURFACE_TARGETS_HLSLI
#define MATERIALS_SURFACE_TARGETS_HLSLI

// The surface targets the module's shaders write, by id (SurfaceContract.h's kEvaluationWrite targets). The host maps an id to
// the descriptor index of the resource it registered under the target's name:
//   uint MaterialsHostSurfaceTarget(uint target)   (MaterialsHost/materials_surface.hlsli)
//   uint MaterialsHostSurfaceRecordCursor()        the RECORD_CURSOR target's index alone, naming no other target
//   MaterialSurfaceWriteTargets MaterialsHostSurfaceWriteTargets()
//                                                  the contributor write's targets (materials.surface.write) alone, naming
//                                                  no record-offset, pool or cursor target
// and gives the view direction at a pixel of its primary view, which the writer folds emission at (normal form N8):
//   float3 MaterialsHostSurfaceView(uint2 pixel)   unit, world space, toward the viewer

#define MATERIAL_SURFACE_TARGET_BASE_COLOR_OPACITY 0u // R8G8B8A8_UNorm   (float4)
#define MATERIAL_SURFACE_TARGET_NORMAL_ROUGHNESS 1u   // R16G16B16A16_Float
#define MATERIAL_SURFACE_TARGET_SPECULAR_AO 2u        // R8G8B8A8_UNorm: sqrt(F0).rgb, AO (BF-21)
#define MATERIAL_SURFACE_TARGET_EMISSIVE 3u           // R16G16B16A16_Float: emission, EON sigma (layout 7)
#define MATERIAL_SURFACE_TARGET_MOTION 4u             // R16G16_Float     (float2)
#define MATERIAL_SURFACE_TARGET_IDENTITY 7u           // R32G32_UInt      (uint2)
#define MATERIAL_SURFACE_TARGET_RECORDS 8u            // MaterialSurfaceRecord per pixel
#define MATERIAL_SURFACE_TARGET_SLAB_HEADER 9u        // R32_UInt: the layout-7 header (surfaceHeader.hlsli)
#define MATERIAL_SURFACE_TARGET_RECORD_OFFSET 10u     // R32_UInt: a complex pixel's record offset
#define MATERIAL_SURFACE_TARGET_RECORD_POOL 11u       // uint words: the per-frame record pool
#define MATERIAL_SURFACE_TARGET_RECORD_CURSOR 12u     // uint: the pool's allocation cursor (word 0)

// Descriptor indices of the targets a writer stores a pixel's guides, identity and record in. A host's pipeline slot scan
// follows calls by name, so a pass that writes only these (a contributor) resolves them through
// MaterialsHostSurfaceWriteTargets rather than MaterialsHostSurfaceTarget, which reaches every target's name.
struct MaterialSurfaceWriteTargets
{
    uint baseColorOpacity;
    uint normalRoughness;
    uint specularAo;
    uint emissive;
    uint motion;
    uint identity;
    uint records;
    uint slabHeader;
};

#include "MaterialsHost/materials_surface.hlsli"

#endif // MATERIALS_SURFACE_TARGETS_HLSLI
