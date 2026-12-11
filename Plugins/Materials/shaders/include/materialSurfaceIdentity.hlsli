#ifndef MATERIALS_MATERIAL_SURFACE_IDENTITY_HLSLI
#define MATERIALS_MATERIAL_SURFACE_IDENTITY_HLSLI

// What every material evaluation writer stores beside the closures (SurfaceContract.h's kEvaluationWrite targets): the guide
// targets, motion and header as one write, and the pixel's identity and SARP record. A host's own surface write
// (materialHostSurfaceWrite.hlsli), the compiled-program writer (materialProgramEvaluation.hlsli) and the contributor write
// (materialSurfaceWrite.hlsli) share them.

#include "MaterialsShaders/include/surfaceTargets.hlsli"

// A pixel's record (SARPSurfaceRecordV1's layout, 32 bytes: surface::kRecordStride).
struct MaterialSurfaceRecord
{
    uint2 sourceObjectId;
    uint2 sourceMaterialId;
    uint materialTableIndex;
    uint semanticFamilyAndPayload;
    uint flags;
    uint diagnosticReason;
};

// The guide targets, the motion vector and the header, through targets the caller resolved (a contributor's from
// MaterialsHostSurfaceWriteTargets, which names no record target).
void MaterialWriteSurfaceGuides(MaterialSurfaceWriteTargets targets, uint2 pixel, float4 baseColorOpacity, float4 normalRoughness,
    float4 specularAo, float4 emissive, float2 motionVector, uint header)
{
    RWTexture2D<float4> baseColorTexture = ResourceDescriptorHeap[targets.baseColorOpacity];
    RWTexture2D<float4> normalTexture = ResourceDescriptorHeap[targets.normalRoughness];
    RWTexture2D<float4> specularTexture = ResourceDescriptorHeap[targets.specularAo];
    RWTexture2D<float4> emissiveTexture = ResourceDescriptorHeap[targets.emissive];
    RWTexture2D<float2> motionTexture = ResourceDescriptorHeap[targets.motion];
    RWTexture2D<uint> headerTexture = ResourceDescriptorHeap[targets.slabHeader];
    baseColorTexture[pixel] = baseColorOpacity;
    normalTexture[pixel] = normalRoughness;
    specularTexture[pixel] = specularAo;
    emissiveTexture[pixel] = emissive;
    motionTexture[pixel] = motionVector;
    headerTexture[pixel] = header;
}

// identity.y: the semantic family, the payload profile and the record's flags.
uint MaterialSurfaceIdentityWord(uint semanticFamily, uint payloadProfile, uint flags)
{
    return (semanticFamily & 0xffu) | ((payloadProfile & 0xffu) << 8u) | ((flags & 0xffffu) << 16u);
}

// The guide targets, the motion vector and the header (and the record offset of a pixel that has a record).
void MaterialWriteSurfaceTargets(uint2 pixel, float4 baseColorOpacity, float4 normalRoughness, float4 specularAo, float4 emissive,
    float2 motionVector, uint header, bool hasRecord, uint recordOffset)
{
    MaterialSurfaceWriteTargets targets;
    targets.baseColorOpacity = MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_BASE_COLOR_OPACITY);
    targets.normalRoughness = MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_NORMAL_ROUGHNESS);
    targets.specularAo = MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_SPECULAR_AO);
    targets.emissive = MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_EMISSIVE);
    targets.motion = MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_MOTION);
    targets.identity = MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_IDENTITY);
    targets.records = MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORDS);
    targets.slabHeader = MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_SLAB_HEADER);
    MaterialWriteSurfaceGuides(targets, pixel, baseColorOpacity, normalRoughness, specularAo, emissive, motionVector, header);
    if (hasRecord)
    {
        RWTexture2D<uint> offsetTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORD_OFFSET)];
        offsetTexture[pixel] = recordOffset;
    }
}

// The pixel's identity and its SARP record. One record for the lanes of a wave whose records are equal, kept at the lowest of
// their pixel indices: the contract indexes records through identity.x, not by pixel, and a record a pixel was 32 of the 84
// bytes material evaluation wrote a pixel. Each pass of the loop takes the first remaining lane's record and retires the lanes
// that match it; waves hold a few distinct records.
void MaterialWriteSurfaceIdentity(uint2 pixel, MaterialSurfaceRecord record, uint semanticFamily, uint payloadProfile)
{
    RWTexture2D<uint2> surfaceIdentity = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_IDENTITY)];
    RWStructuredBuffer<MaterialSurfaceRecord> surfaceRecords = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORDS)];
    uint width;
    uint height;
    surfaceIdentity.GetDimensions(width, height);
    const uint recordIndex = pixel.y * width + pixel.x;
    const uint4 recordLo = uint4(record.sourceObjectId, record.sourceMaterialId);
    const uint4 recordHi = uint4(record.materialTableIndex, record.semanticFamilyAndPayload, record.flags, record.diagnosticReason);
    uint sharedRecordIndex = recordIndex;
    [loop]
    for (;;)
    {
        if (all(WaveReadLaneFirst(recordLo) == recordLo) && all(WaveReadLaneFirst(recordHi) == recordHi))
        {
            sharedRecordIndex = WaveActiveMin(recordIndex);
            break;
        }
    }
    surfaceIdentity[pixel] = uint2(sharedRecordIndex, MaterialSurfaceIdentityWord(semanticFamily, payloadProfile, record.flags));
    if (sharedRecordIndex == recordIndex)
    {
        surfaceRecords[recordIndex] = record;
    }
}

#endif // MATERIALS_MATERIAL_SURFACE_IDENTITY_HLSLI
