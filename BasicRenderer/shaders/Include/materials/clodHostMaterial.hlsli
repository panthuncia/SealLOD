#ifndef BR_CLOD_HOST_MATERIAL_HLSLI
#define BR_CLOD_HOST_MATERIAL_HLSLI

// BasicRenderer's implementation of the CLod host material interface (CLodHost/clod_material.hlsli). CLod hands it an opaque
// material slot and a geometry feature mask (clod/clodMaterialSlot.hlsli); this file is the only CLod-facing code that knows
// what a slot names in BR.
//
// In BR a slot is a row of Builtin::PerMeshBuffer, the material record table: a mesh's own record, a material override's or a
// hierarchy root's palette row, each two words (PerMeshCB and CLodMaterialPaletteEntry in ShaderBuffers.h):
// - materialDataIndex: the PerMaterialDataBuffer row;
// - the raster bucket, a MaterialManager raster bucket whose MaterialRasterFlags pick the raster PSO.
// BR interns the record per drawing mesh and material when it registers the mesh (ComposeRuntimeRasterFlags,
// ComposeDirectStaticRasterFlags), so the mesh's geometry variant (skinning, vertex colours) is already folded into the bucket.
// The per-pixel geometry bits come in through featureMask.

#include "Common/defines.h"
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/materialFlags.hlsli"
#include "CLodShaders/include/clodMaterialSlot.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"

// One BR material record. Its layout is CLodMaterialPaletteEntry's.
struct ClodHostMaterialRecord
{
    uint materialDataIndex;
    uint rasterBucket;
};

ClodHostMaterialRecord ClodHostLoadMaterialRecord(uint materialSlot)
{
    StructuredBuffer<ClodHostMaterialRecord> records = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMeshBuffer)];
    return records[materialSlot];
}

// The host bins' fixed slots (BasicRenderer/Pipeline/MaterialBinKeys.h; docs/material/Materials_Cutover.md stage 14f).
#define BR_MATERIAL_BIN_NONE 0u
#define BR_MATERIAL_BIN_TERRAIN 1u
#define BR_MATERIAL_BIN_TERRAIN_REYES 2u
#define BR_MATERIAL_BIN_REYES_FALLBACK 4u

// The material evaluation bin a visibility pixel lists under when its material is not bound to a compiled program
// (materials_classify.hlsli tries the binding first): terrain's bins, or the fixed bins that are never evaluated. Every voxel
// shares the voxel fallback bin, which the binning passes pass as VISBUF_VOXEL_MATERIAL_BIN_INDEX; a voxel needs no slot.
uint ClodHostMaterialBin(uint materialSlot, uint featureMask)
{
    if ((featureMask & CLOD_GEOMETRY_FEATURE_VOXEL) != 0u)
    {
        return VISBUF_VOXEL_MATERIAL_BIN_INDEX;
    }
    const bool reyesPatch = (featureMask & CLOD_GEOMETRY_FEATURE_REYES_PATCH) != 0u;
    const ClodHostMaterialRecord record = ClodHostLoadMaterialRecord(materialSlot);
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    if ((materials[record.materialDataIndex].materialFlags & MATERIAL_TERRAIN) != 0u)
    {
        return reyesPatch ? BR_MATERIAL_BIN_TERRAIN_REYES : BR_MATERIAL_BIN_TERRAIN;
    }
    return reyesPatch ? BR_MATERIAL_BIN_REYES_FALLBACK : BR_MATERIAL_BIN_NONE;
}

// The raster bucket a cluster is sorted into. The bucket's raster flags (published with the buckets) choose its PSO. A material
// row live on a blended program draws in one of the program's forward buckets (docs/material/Materials_Cutover.md stages 6 and
// 6c; the program table's Materials::Programs::ForwardBuckets), where AVBOIT runs the program's kernel. The program has a
// bucket per geometry key, the base bucket's skinned bit (BR_MATERIAL_RASTER_FLAGS_SKINNED in Materials::Programs::BucketFlags):
// a row's entry is (bucket + 1 without it, bucket + 1 with it), 0 while not live. Reyes patches keep their own bucket: AVBOIT
// rasterizes clusters only.
//
// An entry with BR_MATERIAL_FORWARD_BUCKET_HELD names the bucket of a program the row is not live on yet (stage 14b): the row
// draws in that bucket and its kernel discards it (ClodHostForwardHeld), so it draws nothing until it is live.
#define BR_MATERIAL_FORWARD_BUCKET_HELD 0x80000000u // BrMaterialPrograms.h kForwardBucketHeld

uint ClodHostForwardEntry(ClodHostMaterialRecord record)
{
    StructuredBuffer<uint2> forwardBuckets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::ForwardBuckets)];
    const uint2 forward = forwardBuckets[record.materialDataIndex];
    if (all(forward == 0u))
    {
        return 0u;
    }
    StructuredBuffer<uint> bucketFlags = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::BucketFlags)];
    return (bucketFlags[record.rasterBucket] & BR_MATERIAL_RASTER_FLAGS_SKINNED) != 0u ? forward.y : forward.x;
}

uint ClodHostRasterBucket(uint materialSlot, uint featureMask)
{
    const ClodHostMaterialRecord record = ClodHostLoadMaterialRecord(materialSlot);
    if ((featureMask & CLOD_GEOMETRY_FEATURE_REYES_PATCH) == 0u)
    {
        const uint bucket = ClodHostForwardEntry(record) & ~BR_MATERIAL_FORWARD_BUCKET_HELD;
        if (bucket != 0u)
        {
            return bucket - 1u;
        }
    }
    return record.rasterBucket;
}

// Whether a cluster's row is held in its forward bucket (above).
bool ClodHostForwardHeld(uint materialSlot)
{
    return (ClodHostForwardEntry(ClodHostLoadMaterialRecord(materialSlot)) & BR_MATERIAL_FORWARD_BUCKET_HELD) != 0u;
}

// BR's material table row for a slot: what BR's material evaluation reads material data with.
uint ClodHostMaterialDataIndex(uint materialSlot)
{
    return ClodHostLoadMaterialRecord(materialSlot).materialDataIndex;
}

// The raster material CLod carries for a slot (CLodHost/clod_material_raster.hlsli and its ray and displacement siblings take it).
// In BR it is the material table row, so the raster-time functions read the row they always read.
uint ClodHostRasterMaterial(uint materialSlot)
{
    return ClodHostLoadMaterialRecord(materialSlot).materialDataIndex;
}

#endif // BR_CLOD_HOST_MATERIAL_HLSLI
