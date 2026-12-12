#ifndef MATERIALS_MATERIAL_HOST_SURFACE_WRITE_HLSLI
#define MATERIALS_MATERIAL_HOST_SURFACE_WRITE_HLSLI

// The pieces a host's own surface write stores its surface with (materialEvaluation.hlsli, MATERIALS_HOST_SURFACE_WRITE; for
// BasicRenderer, the terrain's: Materials_Cutover.md C5): the record allocation (surfaceRecordAllocation.hlsli), the tree encoder
// (MaterialsEncodeTree, surfaceRecord.hlsli) with the emission fold (MaterialsTreeFoldEmission, surfaceLighting.hlsli), the
// guide targets (MaterialWriteSurfaceTargets, materialSurfaceGuides.hlsli). The host writes its identity itself
// (MATERIALS_HOST_SURFACE_IDENTITY, surfaceTargets.hlsli).
// Compiled programs write through their own writer (materialProgramEvaluation.hlsli).
//
// A pixel whose tree is one closure with no glint may write its guide targets directly with header MATERIALS_HEADER_SIMPLE_SLAB
// (F0 square-root encoded, BF-21; Emissive.a the EON sigma), as the encoder writes a simple pixel. Any other pixel takes a record
// (MaterialSurfaceRecordWords, MaterialSurfaceAllocateRecord) and encodes its tree there.
//
// The host implements MaterialsHostSurfaceView (surfaceTargets.hlsli); the targets are read by the module's names. The evaluation passes
// declare the closure tables (the emission fold reads them). MATERIALS_FORM_MAX_CLOSURES sizes the tree and its encoder: 3 unless
// the host sets fewer before including this (the format holds 4; Materials_Renderer_Storage.md §5).

#if !defined(MATERIALS_FORM_MAX_CLOSURES)
#define MATERIALS_FORM_MAX_CLOSURES 3
#endif
#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"

void MaterialSurfacePoolStore(uint address, uint value)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordPool)];
    pool[address] = value;
}
#define MATERIALS_RECORD_POOL_STORE(address, value) MaterialSurfacePoolStore(address, value)

#include "MaterialsShaders/include/surfaceRecordAllocation.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"
#include "MaterialsShaders/include/materialSurfaceGuides.hlsli"

#endif // MATERIALS_MATERIAL_HOST_SURFACE_WRITE_HLSLI
