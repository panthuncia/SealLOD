#ifndef BR_HAIR_SURFACE_WRITE_V1_HLSLI
#define BR_HAIR_SURFACE_WRITE_V1_HLSLI

// BasicRenderer's hair.surface.write.v1 (Plugins/Hair/shaders/interfaces/hairSurfaceWrite.v1.hlsli): the canonical surface
// (WriteCanonicalSurfaceSample in canonicalSurface.hlsl) with payload profile 0, so the payload targets are not read for
// the pixel and are left alone; one SARPSurfaceRecordV1 a pixel, at the pixel's own index, with semantic family and
// payload profile 0 and no flags (OpenPBR table row 0 supplies what the targets do not carry); and the depth in the three
// forms the frame holds it (PerViewPrimaryDepthCopyCS). Resources: the Builtin::Surface targets and records, mip 0 of
// Builtin::PrimaryCamera::LinearDepthMap, Builtin::PrimaryCamera::ProjectedDepthTexture and Builtin::Surface::DeviceDepth,
// all written (BrHairShaderInterfaces.cpp).

#include "HairHost/brHairHostCommon.hlsli"

void HairSurfaceWrite(uint2 pixel, HairSurfaceSample surface)
{
    RWTexture2D<float4> baseColorOpacity = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity)];
    RWTexture2D<float4> normalRoughness = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
    RWTexture2D<float4> specularAo = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SpecularAo)];
    RWTexture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Emissive)];
    RWTexture2D<float2> motion = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Motion)];
    RWTexture2D<uint2> identity = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Identity)];
    RWStructuredBuffer<SARPSurfaceRecordV1> records = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Records)];
    baseColorOpacity[pixel] = float4(surface.baseColor, surface.opacity);
    normalRoughness[pixel] = float4(surface.normal, surface.roughness);
    specularAo[pixel] = float4(surface.specularColor, surface.ambientOcclusion);
    emissive[pixel] = float4(surface.emissive, 0.0f);
    motion[pixel] = surface.motion;
    identity[pixel] = uint2(surface.recordIndex, 0u);
    SARPSurfaceRecordV1 record = (SARPSurfaceRecordV1)0;
    record.sourceObjectId = surface.objectId;
    record.sourceMaterialId = surface.materialId;
    records[surface.recordIndex] = record;
}

// Linear view depth, and device depth for the unjittered projection twice: the projected depth the passes after this one
// read, and the canonical surface's own.
void HairSurfaceWriteDepth(uint2 pixel, float linearDepth, float deviceDepth)
{
    RWTexture2D<float> linearDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    RWTexture2D<float> projectedDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::ProjectedDepthTexture)];
    RWTexture2D<float> deviceDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::DeviceDepth)];
    linearDepthTexture[pixel] = linearDepth;
    projectedDepthTexture[pixel] = deviceDepth;
    deviceDepthTexture[pixel] = deviceDepth;
}

#endif // BR_HAIR_SURFACE_WRITE_V1_HLSLI
