#ifndef MATERIALS_SURFACE_TARGETS_HLSLI
#define MATERIALS_SURFACE_TARGETS_HLSLI

// The surface targets the module's shaders write (SurfaceContract.h's kEvaluationWrite targets). They read them by the primary
// classification's export names, ResourceDescriptorIndex(Materials::Surface::<plane>) (surface::ExportName): a host that binds
// an export to a name of its own gets the export name as a shader slot alias, and a pass that writes another classification's
// surface names its targets under these names:
//   BaseColorOpacity  R8G8B8A8_UNorm               NormalRoughness  R16G16B16A16_Float
//   SpecularAo        R8G8B8A8_UNorm: sqrt(F0).rgb, AO (BF-21)
//   Emissive          R16G16B16A16_Float: emission, EON sigma (layout 7)
//   Motion            R16G16_Float                 Identity         R32G32_UInt
//   Records           MaterialSurfaceRecord per pixel
//   SlabHeader        R32_UInt: the layout-7 header (surfaceHeader.hlsli)
//   RecordOffset      R32_UInt: a complex pixel's record offset
//   RecordPool        uint words: the per-frame record pool (content-sized, Published)
//   RecordCursor      uint: the pool's allocation cursor (word 0)
// The host implements
//   MaterialSurfaceWriteTargets MaterialsHostSurfaceWriteTargets()
//                                                  the contributor write's targets (materials.surface.write) alone, naming
//                                                  no record-offset, pool or cursor target
// and gives the view direction at a pixel of its primary view, which the writer folds emission at (normal form N8):
//   float3 MaterialsHostSurfaceView(uint2 pixel)   unit, world space, toward the viewer

// Descriptor indices of the targets a writer stores a pixel's guides, identity and record in. A host's pipeline slot scan
// follows calls by name, so a pass that writes only these (a contributor) resolves them through
// MaterialsHostSurfaceWriteTargets, which names no other target.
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
