#ifndef __BR_TERRAIN_SURFACE_WRITE_HLSLI__
#define __BR_TERRAIN_SURFACE_WRITE_HLSLI__

// The terrain's surface write (Materials_Cutover.md C5): the materials module's host surface write
// (MATERIALS_HOST_SURFACE_WRITE, MaterialsShaders/include/materialEvaluation.hlsli) for terrain evaluation, the region pass and
// material evaluation's terrain variants. Included after the module's pieces (materialHostSurfaceWrite.hlsli), which it uses.
//
// A pixel without a glint is simple: its guide targets are its closure, written directly as the module's encoder writes a simple
// pixel. A glint pixel stores its tree (terrainSurfaceTree.hlsli) through MaterialsEncodeTree, in a record the wave allocates.

#include "include/materials/terrainSurfaceTree.hlsli"

void BrTerrainWriteSurface(uint2 pixel, float2 motionVector, BrTerrainMaterial material)
{
    const TerrainSurface surface = material.surface;
    const SlabMaterialBase base = BrTerrainSlabBase(surface);
    const bool hasGlint = surface.glintEnabled != 0u;

    float4 guideBaseColor = float4(base.diffuseAlbedo, saturate(surface.opacity));
    float4 guideNormal = float4(normalize(surface.normalWS), saturate(surface.roughness));
    // F0 square-root encoded (BF-21), as the module's encoder stores a simple pixel.
    float4 guideSpecular = float4(sqrt(saturate(base.f0)), saturate(surface.ambientOcclusion));
    float4 guideEmissive = float4(surface.emissive, base.diffuseRoughness);
    uint header = MATERIALS_HEADER_SIMPLE_SLAB;
    bool hasRecord = false;
    uint recordOffset = 0u;

    const uint bound = hasGlint ? MaterialSurfaceRecordWords(false, false, true, false, surface.normalWS, surface.normalWS) : 0u;
    uint offset;
    [branch]
    if (MaterialSurfaceAllocateRecord(hasGlint, bound, offset))
    {
        MaterialsTree tree = BrTerrainSurfaceTree(surface, surface.normalWS);
        [branch]
        if (any(surface.emissive != 0.0f))
        {
            MaterialsTreeFoldEmission(tree, MaterialsHostSurfaceView(pixel));
        }
        const MaterialsEncodedSurface encoded = MaterialsEncodeTree(tree, offset);
        guideBaseColor = encoded.baseColorOpacity;
        guideNormal = encoded.normalRoughness;
        guideSpecular = encoded.specularAo;
        guideEmissive = encoded.emissive;
        header = encoded.header;
        hasRecord = encoded.recordWords > 0u;
        recordOffset = offset;
    }

    MaterialWriteSurfaceTargets(pixel, guideBaseColor, guideNormal, guideSpecular, guideEmissive, motionVector, header, hasRecord, recordOffset);

    const uint glintFlag = hasGlint ? (1u << 12u) : 0u;
    const uint metallicWorkflow = surface.metallic > 0.0f ? (1u << 8u) : 0u;
    // The identity hook's record (materials_surface.hlsli).
    SARPSurfaceRecordV1 record = (SARPSurfaceRecordV1)0;
    record.sourceObjectId = material.sourceObjectId;
    record.sourceMaterialId = material.sourceMaterialId;
    record.materialTableIndex = material.materialTableIndex;
    record.semanticFamilyAndPayload = material.semanticFamily & 0xffffu; // payload profile 0
    record.flags = material.surfaceFlags | glintFlag | metallicWorkflow | SURFACE_FLAG_SLAB;
    record.diagnosticReason = material.diagnosticReason;
    MaterialsHostWriteSurfaceIdentity(pixel, record);
}

void MaterialsHostWriteSurface(uint2 pixel, MaterialsHostPixelSample sample)
{
    BrTerrainWriteSurface(pixel, sample.motionVector, sample.terrain);
}

#endif // __BR_TERRAIN_SURFACE_WRITE_HLSLI__
