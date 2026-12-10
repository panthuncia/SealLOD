#ifndef BR_CLOD_HOST_MATERIAL_HLSLI
#define BR_CLOD_HOST_MATERIAL_HLSLI

// BasicRenderer's implementation of the CLod host material interface (CLodHost/clod_material.hlsli). CLod hands it an opaque
// material slot and a geometry feature mask (clod/clodMaterialSlot.hlsli); this file is the only CLod-facing code that knows
// what a slot names in BR.
//
// In BR a slot is a row of Builtin::PerMeshBuffer, the material record table: a mesh's own record, a material override's or a
// hierarchy root's palette row, each four words (PerMeshCB and CLodMaterialPaletteEntry in ShaderBuffers.h):
// - materialDataIndex: the PerMaterialDataBuffer row;
// - the material evaluation bins, the MaterialManager compile-flag slots for ordinary and Reyes patch pixels;
// - the raster bucket, a MaterialManager raster bucket whose MaterialRasterFlags pick the raster PSO.
// BR interns the record per drawing mesh and material when it registers the mesh (ComposeMaterialEvalVariantSet,
// ComposeRuntimeRasterFlags, ComposeDirectStaticRasterFlags), so the mesh's geometry variant (skinning, vertex colours) is
// already folded into the bins and the bucket. The per-pixel geometry bits come in through featureMask.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "CLodShaders/include/clodMaterialSlot.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"

// One BR material record. Its layout is CLodMaterialPaletteEntry's.
struct ClodHostMaterialRecord
{
    uint materialDataIndex;
    uint evalBin;
    uint reyesEvalBin;
    uint rasterBucket;
};

ClodHostMaterialRecord ClodHostLoadMaterialRecord(uint materialSlot)
{
    StructuredBuffer<ClodHostMaterialRecord> records = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMeshBuffer)];
    return records[materialSlot];
}

// The material evaluation bin a visibility pixel is histogrammed and listed under (VisUtil.hlsl). Every voxel shares the
// voxel evaluation variant's bin, which the binning passes pass as VISBUF_VOXEL_MATERIAL_BIN_INDEX; a voxel needs no slot.
uint ClodHostMaterialBin(uint materialSlot, uint featureMask)
{
    if ((featureMask & CLOD_GEOMETRY_FEATURE_VOXEL) != 0u)
    {
        return VISBUF_VOXEL_MATERIAL_BIN_INDEX;
    }
    const ClodHostMaterialRecord record = ClodHostLoadMaterialRecord(materialSlot);
    return (featureMask & CLOD_GEOMETRY_FEATURE_REYES_PATCH) != 0u ? record.reyesEvalBin : record.evalBin;
}

// The raster bucket a cluster is sorted into. The bucket's raster flags (published with the buckets) choose its PSO. A material
// row live on a blended program draws in the program's forward bucket (docs/material/Materials_Cutover.md stage 6; the program
// table's Materials::Programs::ForwardBuckets), where AVBOIT runs the program's kernel; Reyes patches and skinned geometry keep
// their own bucket (MaterialRasterFlagsSkinned in Materials::Programs::BucketFlags).
#define BR_RASTER_FLAGS_SKINNED (1u << 3u)
uint ClodHostRasterBucket(uint materialSlot, uint featureMask)
{
    const ClodHostMaterialRecord record = ClodHostLoadMaterialRecord(materialSlot);
    if ((featureMask & CLOD_GEOMETRY_FEATURE_REYES_PATCH) == 0u)
    {
        StructuredBuffer<uint> forwardBuckets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::ForwardBuckets)];
        const uint forward = forwardBuckets[record.materialDataIndex];
        if (forward != 0u)
        {
            StructuredBuffer<uint> bucketFlags = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::BucketFlags)];
            if ((bucketFlags[record.rasterBucket] & BR_RASTER_FLAGS_SKINNED) == 0u)
            {
                return forward - 1u;
            }
        }
    }
    return record.rasterBucket;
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
