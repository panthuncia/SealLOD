#ifndef MATERIALS_SURFACE_TARGETS_HLSLI
#define MATERIALS_SURFACE_TARGETS_HLSLI

// The surface targets the module's shaders write (SurfaceContract.h's kEvaluationWrite targets). They read them by
// classification-neutral slots, ResourceDescriptorIndex(Materials::Slot::<plane>) (surface::SlotName), which every pass that
// runs them maps to its own classification's plane (W11: evaluation::Pass declares the classification's export, or the host's
// name for it, and names it under the slot; the record pool and cursor are the module's one pair):
//   BaseColorOpacity  R8G8B8A8_UNorm               NormalRoughness  R16G16B16A16_Float
//   SpecularAo        R8G8B8A8_UNorm: sqrt(F0).rgb, AO (BF-21)
//   Emissive          R16G16B16A16_Float: emission, EON sigma (layout 7)
//   Motion            R16G16_Float                 Identity         R32G32_UInt
//   Records           the host's identity record per pixel (ModuleOptions::surfaceRecordStride bytes)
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
// and may implement the identity hook (OD22), which the module's writers call after their surface write when the host defines
// MATERIALS_HOST_SURFACE_IDENTITY (without it, nothing writes Identity or Records):
//   MaterialsHostSurfaceIdentity                   the host's identity of a pixel, which its MaterialsHostResolveProgramPixel
//                                                  fills (MaterialsProgramPixel::identity) and its own surface write builds
//   void MaterialsHostWriteSurfaceIdentity(uint2 pixel, MaterialsHostSurfaceIdentity identity)
//                                                  after a material evaluation writer's write: Identity and Records by their
//                                                  slots (Materials::Slot::Identity, Records), which the pass maps
//   void MaterialsHostWriteContributorIdentity(MaterialSurfaceWriteTargets targets, uint2 pixel, uint recordIndex,
//       uint2 objectId, uint2 materialId, uint semanticFamily, uint flags, bool slab)
//                                                  after a contributor's write (materialSurfaceWrite.hlsli): its provenance,
//                                                  in targets.identity and targets.records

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
