#ifndef BR_CLOD_HOST_MATERIAL_HLSLI
#define BR_CLOD_HOST_MATERIAL_HLSLI

// BasicRenderer's implementation of the CLod host material interface (host/clod_material.hlsli). CLod hands it an opaque
// material slot and a geometry feature mask (clod/clodMaterialSlot.hlsli); this file is the only CLod-facing code that knows
// what a slot names in BR.
//
// In BR a slot names a material record: a palette row (Builtin::CLod::MaterialPalettes) or a mesh's PerMeshBuffer row,
// which hold the same four words (CLodMaterialPaletteEntry and the head of PerMeshCB in ShaderBuffers.h):
// - materialDataIndex: the PerMaterialDataBuffer row;
// - the material evaluation bins, the MaterialManager compile-flag slots for ordinary and Reyes patch pixels;
// - the raster bucket, a MaterialManager raster bucket whose MaterialRasterFlags pick the raster PSO.
// BR interns the record per drawing mesh and material when it registers the mesh (ComposeMaterialEvalVariantSet,
// ComposeRuntimeRasterFlags, ComposeDirectStaticRasterFlags), so the mesh's geometry variant (skinning, vertex colours) is
// already folded into the bins and the bucket. The per-pixel geometry bits come in through featureMask.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/clod/clodMaterialSlot.hlsli"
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
    ClodHostMaterialRecord record;
    if ((materialSlot & CLOD_MATERIAL_SLOT_MESH_RECORD) != 0u)
    {
        StructuredBuffer<PerMeshBuffer> meshes = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMeshBuffer)];
        const PerMeshBuffer mesh = meshes[materialSlot & ~CLOD_MATERIAL_SLOT_MESH_RECORD];
        record.materialDataIndex = mesh.materialDataIndex;
        record.evalBin = mesh.materialEvalCompileFlagsID;
        record.reyesEvalBin = mesh.materialReyesEvalCompileFlagsID;
        record.rasterBucket = mesh.rasterBucketIndex;
    }
    else
    {
        StructuredBuffer<ClodHostMaterialRecord> palettes =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CLod::MaterialPalettes)];
        record = palettes[materialSlot];
    }
    return record;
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

// The raster bucket a cluster is sorted into. The bucket's raster flags (published with the buckets) choose its PSO.
uint ClodHostRasterBucket(uint materialSlot, uint featureMask)
{
    return ClodHostLoadMaterialRecord(materialSlot).rasterBucket;
}

// BR's material table row for a slot: what BR's material evaluation reads material data with.
uint ClodHostMaterialDataIndex(uint materialSlot)
{
    return ClodHostLoadMaterialRecord(materialSlot).materialDataIndex;
}

// The raster material CLod carries for a slot (host/clod_material_raster.hlsli and its ray and displacement siblings take it).
// In BR it is the material table row, so the raster-time functions read the row they always read.
uint ClodHostRasterMaterial(uint materialSlot)
{
    return ClodHostLoadMaterialRecord(materialSlot).materialDataIndex;
}

#endif // BR_CLOD_HOST_MATERIAL_HLSLI
