#ifndef OIT_FRAGMENT_HLSLI
#define OIT_FRAGMENT_HLSLI

// The transparency module's fragment interface (oit.fragment.v1): what a geometry provider's transparent pixel shaders call in
// each phase, so the provider knows nothing of AVBOIT's volumes. A provider's pass binds the frame's AVBOIT configuration
// (oit::res::Config, CLodAVBOITConfig) and declares the phase's resources (OitResourceNames.h); its fragments then call:
//
//   occupancy phase (low resolution raster):
//     void OitWriteOccupancy(config, uint2 lowPixel, float linearDepth)
//   capture phase (extinction; low or full resolution raster):
//     void OitCaptureExtinction(config, uint2 lowPixel, float linearDepth, float alpha, float3 albedo, float lowResolutionPixelCoverage)
//         lowResolutionPixelCoverage: the share of a low resolution pixel one fragment covers (1 for a low resolution raster,
//         1 / CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR^2 for a full resolution one)
//   shade phase (full resolution raster, three render targets: accumulation, normalization, shading extinction):
//     bool OitShadeTransmittance(config, OitViewConstants view, uint2 pixel, float linearDepth, out float3 transmittance)
//         false: the fragment is hidden behind the transmittance threshold and writes zeros
//     void OitShadeOutputs(float alpha, float3 albedo, float3 transmittance, float3 radiance,
//                          out float4 accumulation, out float4 normalization, out float4 shadingExtinction)
//
// alpha is the fragment's opacity (saturated), albedo the tint chromatic extinction uses, radiance what the host's shading
// returns (oit.shading.v1 OitHostShade). A provider tests its fragments against its own opaque depth before calling these.
// The helpers below them (slice coordinates, transmittance sampling) are include/oit/avboitCommon.hlsli's.

#include "OitShaders/include/avboitCommon.hlsli"

void OitWriteOccupancy(CLodAVBOITConfig config, uint2 lowPixel, float linearDepth)
{
    const float virtualSliceCoordinate = ComputeBaseDepthSliceCoordinate(config, linearDepth);
    const uint virtualSliceIndex0 = min((uint)floor(virtualSliceCoordinate), config.virtualSliceCount - 1u);
    const uint virtualSliceIndex1 = min(virtualSliceIndex0 + 1u, config.virtualSliceCount - 1u);
    RWTexture2D<float> occupancyTexture = ResourceDescriptorHeap[config.occupancyUAVDescriptorIndex];
    RWTexture2D<uint> occupancySliceMaskTexture = ResourceDescriptorHeap[config.occupancySliceMaskUAVDescriptorIndex];
    occupancyTexture[lowPixel] = 1.0f;

    const uint sliceBit0 = 1u << virtualSliceIndex0;
    const uint sliceBit1 = 1u << virtualSliceIndex1;
    const uint occupancySliceMask = virtualSliceIndex0 == virtualSliceIndex1 ? sliceBit0 : (sliceBit0 | sliceBit1);
    uint ignoredOccupancyMask;
    InterlockedOr(occupancySliceMaskTexture[lowPixel], occupancySliceMask, ignoredOccupancyMask);
}

void OitCaptureExtinction(CLodAVBOITConfig config, uint2 lowPixel, float linearDepth, float alpha, float3 albedo, float lowResolutionPixelCoverage)
{
    const float sliceCoordinate = ComputeDepthSliceCoordinate(config, linearDepth);
    const uint sliceIndex0 = min((uint)floor(sliceCoordinate), config.sliceCount - 1u);
    const uint sliceIndex1 = min(sliceIndex0 + 1u, config.sliceCount - 1u);

    const float opticalDepth = -log(max(1.0f - alpha, 1.0e-4f)) * lowResolutionPixelCoverage;
    const float sliceWeight1 = saturate(sliceCoordinate - (float)sliceIndex0);
    const float sliceWeight0 = 1.0f - sliceWeight1;

    const bool useChromaticExtinction = UsesChromaticTransmittance(albedo);
    const float opticalDepth0 = opticalDepth * sliceWeight0;
    const float opticalDepth1 = opticalDepth * sliceWeight1;

    if (!useChromaticExtinction)
    {
        uint quantizedExtinction0 = (uint)round(opticalDepth0 * CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE);
        uint quantizedExtinction1 = (uint)round(opticalDepth1 * CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE);
        if (quantizedExtinction0 == 0u && quantizedExtinction1 == 0u)
        {
            if (sliceWeight0 >= sliceWeight1)
            {
                quantizedExtinction0 = 1u;
            }
            else
            {
                quantizedExtinction1 = 1u;
            }
        }

        RWTexture2DArray<uint> scalarExtinctionTexture = ResourceDescriptorHeap[config.scalarExtinctionUAVDescriptorIndex];
        uint ignored;
        if (quantizedExtinction0 != 0u)
        {
            InterlockedAdd(scalarExtinctionTexture[uint3(lowPixel, sliceIndex0)], quantizedExtinction0, ignored);
        }
        if (quantizedExtinction1 != 0u)
        {
            InterlockedAdd(scalarExtinctionTexture[uint3(lowPixel, sliceIndex1)], quantizedExtinction1, ignored);
        }
        return;
    }

    const float3 chromaticOpticalDepth0 = ComputeChromaticExtinctionOpticalDepth(opticalDepth0, albedo);
    const float3 chromaticOpticalDepth1 = ComputeChromaticExtinctionOpticalDepth(opticalDepth1, albedo);
    uint4 quantizedChromaticExtinction0 = uint4(
        (uint)round(chromaticOpticalDepth0.r * CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE),
        (uint)round(chromaticOpticalDepth0.g * CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE),
        (uint)round(chromaticOpticalDepth0.b * CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE),
        0u);
    uint4 quantizedChromaticExtinction1 = uint4(
        (uint)round(chromaticOpticalDepth1.r * CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE),
        (uint)round(chromaticOpticalDepth1.g * CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE),
        (uint)round(chromaticOpticalDepth1.b * CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE),
        0u);
    if ((quantizedChromaticExtinction0.x | quantizedChromaticExtinction0.y | quantizedChromaticExtinction0.z | quantizedChromaticExtinction1.x | quantizedChromaticExtinction1.y | quantizedChromaticExtinction1.z) == 0u)
    {
        if (sliceWeight0 >= sliceWeight1)
        {
            quantizedChromaticExtinction0 = uint4(1u, 1u, 1u, 0u);
        }
        else
        {
            quantizedChromaticExtinction1 = uint4(1u, 1u, 1u, 0u);
        }
    }

    RWTexture2DArray<uint> chromaticExtinctionTexture = ResourceDescriptorHeap[config.chromaticExtinctionUAVDescriptorIndex];
    uint ignored;
    if ((quantizedChromaticExtinction0.x | quantizedChromaticExtinction0.y | quantizedChromaticExtinction0.z) != 0u)
    {
        InterlockedAdd(
            chromaticExtinctionTexture[uint3(lowPixel, GetChromaticExtinctionSliceIndex(config, sliceIndex0, 0u))],
            quantizedChromaticExtinction0.x,
            ignored);
        InterlockedAdd(
            chromaticExtinctionTexture[uint3(lowPixel, GetChromaticExtinctionSliceIndex(config, sliceIndex0, 1u))],
            quantizedChromaticExtinction0.y,
            ignored);
        InterlockedAdd(
            chromaticExtinctionTexture[uint3(lowPixel, GetChromaticExtinctionSliceIndex(config, sliceIndex0, 2u))],
            quantizedChromaticExtinction0.z,
            ignored);
    }
    if ((quantizedChromaticExtinction1.x | quantizedChromaticExtinction1.y | quantizedChromaticExtinction1.z) != 0u)
    {
        InterlockedAdd(
            chromaticExtinctionTexture[uint3(lowPixel, GetChromaticExtinctionSliceIndex(config, sliceIndex1, 0u))],
            quantizedChromaticExtinction1.x,
            ignored);
        InterlockedAdd(
            chromaticExtinctionTexture[uint3(lowPixel, GetChromaticExtinctionSliceIndex(config, sliceIndex1, 1u))],
            quantizedChromaticExtinction1.y,
            ignored);
        InterlockedAdd(
            chromaticExtinctionTexture[uint3(lowPixel, GetChromaticExtinctionSliceIndex(config, sliceIndex1, 2u))],
            quantizedChromaticExtinction1.z,
            ignored);
    }
}

bool OitShadeTransmittance(CLodAVBOITConfig config, OitViewConstants view, uint2 pixel, float linearDepth, out float3 transmittance)
{
    const float sliceCoordinate = ComputeDepthSliceCoordinate(config, linearDepth);
    Texture2DArray<float4> integratedTransmittanceTexture = ResourceDescriptorHeap[config.shadingTransmittanceSRVDescriptorIndex];
    transmittance = SampleIntegratedTransmittanceAtSliceCoordinate(
        integratedTransmittanceTexture,
        config,
        view,
        pixel,
        sliceCoordinate);
    return max(transmittance.r, max(transmittance.g, transmittance.b)) > max(config.zeroTransmittanceThreshold, 1.0e-4f);
}

void OitShadeOutputs(float alpha, float3 albedo, float3 transmittance, float3 radiance,
    out float4 accumulation, out float4 normalization, out float4 shadingExtinction)
{
    const float3 weight = alpha * transmittance;
    const float scalarOpticalDepth = -log(max(1.0f - alpha, 1.0e-4f));
    const float3 shadingOpticalDepth = UsesChromaticTransmittance(albedo)
        ? ComputeChromaticExtinctionOpticalDepth(scalarOpticalDepth, albedo)
        : scalarOpticalDepth.xxx;
    accumulation = float4(radiance * weight, 0.0f);
    normalization = float4(weight, 0.0f);
    shadingExtinction = float4(shadingOpticalDepth * transmittance, 0.0f);
}

#endif // OIT_FRAGMENT_HLSLI
