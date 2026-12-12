#ifndef MATERIALS_MATERIAL_SURFACE_GUIDES_HLSLI
#define MATERIALS_MATERIAL_SURFACE_GUIDES_HLSLI

// What every material evaluation writer stores beside the closures (SurfaceContract.h's kEvaluationWrite targets): the guide
// targets, motion and header as one write. A host's own surface write (materialHostSurfaceWrite.hlsli), the compiled-program
// writer (materialProgramEvaluation.hlsli) and the contributor write (materialSurfaceWrite.hlsli) share them. The pixel's
// identity is the host's (MATERIALS_HOST_SURFACE_IDENTITY, surfaceTargets.hlsli): each writer calls the host's hook after this.

#include "MaterialsShaders/include/surfaceTargets.hlsli"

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

// The guide targets, the motion vector and the header (and the record offset of a pixel that has a record).
void MaterialWriteSurfaceTargets(uint2 pixel, float4 baseColorOpacity, float4 normalRoughness, float4 specularAo, float4 emissive,
    float2 motionVector, uint header, bool hasRecord, uint recordOffset)
{
    MaterialSurfaceWriteTargets targets;
    targets.baseColorOpacity = ResourceDescriptorIndex(Materials::Surface::BaseColorOpacity);
    targets.normalRoughness = ResourceDescriptorIndex(Materials::Surface::NormalRoughness);
    targets.specularAo = ResourceDescriptorIndex(Materials::Surface::SpecularAo);
    targets.emissive = ResourceDescriptorIndex(Materials::Surface::Emissive);
    targets.motion = ResourceDescriptorIndex(Materials::Surface::Motion);
    targets.identity = ResourceDescriptorIndex(Materials::Surface::Identity);
    targets.records = ResourceDescriptorIndex(Materials::Surface::Records);
    targets.slabHeader = ResourceDescriptorIndex(Materials::Surface::SlabHeader);
    MaterialWriteSurfaceGuides(targets, pixel, baseColorOpacity, normalRoughness, specularAo, emissive, motionVector, header);
    if (hasRecord)
    {
        RWTexture2D<uint> offsetTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordOffset)];
        offsetTexture[pixel] = recordOffset;
    }
}

#endif // MATERIALS_MATERIAL_SURFACE_GUIDES_HLSLI
