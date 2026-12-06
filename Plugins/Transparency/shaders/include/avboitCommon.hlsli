#ifndef CLOD_AVBOIT_VBOIT_COMMON_HLSLI
#define CLOD_AVBOIT_VBOIT_COMMON_HLSLI

// The transparency module's fragment helpers (oit.fragment.v1): what a geometry provider's transparent raster passes call to
// write AVBOIT's occupancy and extinction volumes and to shade against the integrated transmittance. CLod's are
// CLodShaders/AVBOITCapture.hlsl and AVBOITShade.hlsl (with CLodShaders/include/clodTransparentSurface.hlsli); the module's own
// screen-space passes (shaders/oit/) use them too. Everything here reads the frame through host/oit_view.hlsli and the AVBOIT
// configuration (CLodAVBOITConfig, include/oit/avboitTypes.hlsli) a provider's pass binds from oit::res::Config.
//
//   float GetAVBOITLuma(float3 value), bool UsesChromaticTransmittance(float3 tint)
//   float3 ComputeChromaticExtinctionOpticalDepth(float scalarOpticalDepth, float3 tint)
//   uint GetChromaticExtinctionSliceIndex(config, sliceIndex, channelIndex)
//   float ComputeBaseDepthSliceCoordinate(config, depth), ComputeDepthSliceCoordinate(config, depth)
//                                                       a fragment's depth to its (depth-warped) slice coordinate
//   float ComputeLookupSliceCoordinate(config, sliceCoordinate)
//   float3 SampleIntegratedTransmittanceAtSliceCoordinate(integratedTransmittance, config, OitViewConstants view, pixel,
//                                                       sliceCoordinate)   the transmittance in front of a fragment

#include "host/oit_view.hlsli"
#include "OitShaders/include/avboitTypes.hlsli"

float GetAVBOITLuma(float3 value)
{
    return dot(value, float3(0.2126f, 0.7152f, 0.0722f));
}

bool UsesChromaticTransmittance(float3 tint)
{
    const float maxChannel = max(tint.r, max(tint.g, tint.b));
    const float minChannel = min(tint.r, min(tint.g, tint.b));
    return maxChannel - minChannel > 1.0e-3f;
}

float3 ComputeChromaticExtinctionOpticalDepth(float scalarOpticalDepth, float3 tint)
{
    const float3 clampedTint = saturate(tint);
    const float3 channelAbsorption = -log(max(clampedTint, 1.0e-3f.xxx));
    const float averageAbsorption = max(
        (channelAbsorption.r + channelAbsorption.g + channelAbsorption.b) / 3.0f,
        1.0e-4f);
    return scalarOpticalDepth * (channelAbsorption / averageAbsorption.xxx);
}

uint GetChromaticExtinctionSliceIndex(CLodAVBOITConfig config, uint sliceIndex, uint channelIndex)
{
    return sliceIndex + channelIndex * config.sliceCount;
}

float ComputeDepthWarpLUTSampleCoordinate(CLodAVBOITConfig config, float baseSliceCoordinate)
{
    if (config.virtualSliceCount <= 1u)
    {
        return 0.0f;
    }

    return saturate(baseSliceCoordinate / (float)(config.virtualSliceCount - 1u)) *
        (float)(CLOD_AVBOIT_VBOIT_DEPTH_WARP_LUT_RESOLUTION - 1u);
}

float ComputeBaseSliceCoordinateFromDepthWarpLUTSampleCoordinate(CLodAVBOITConfig config, float lutSampleCoordinate)
{
    if (config.virtualSliceCount <= 1u)
    {
        return 0.0f;
    }

    return saturate(lutSampleCoordinate / (float)(CLOD_AVBOIT_VBOIT_DEPTH_WARP_LUT_RESOLUTION - 1u)) *
        (float)(config.virtualSliceCount - 1u);
}

float SampleDepthWarpLUT(
    StructuredBuffer<CLodAVBOITDepthWarpLUTEntry> depthWarpLUT,
    float lutSampleCoordinate)
{
    const uint lutIndex0 = min(
        (uint)floor(lutSampleCoordinate),
        CLOD_AVBOIT_VBOIT_DEPTH_WARP_LUT_RESOLUTION - 1u);
    const uint lutIndex1 = min(
        lutIndex0 + 1u,
        CLOD_AVBOIT_VBOIT_DEPTH_WARP_LUT_RESOLUTION - 1u);
    const CLodAVBOITDepthWarpLUTEntry depthWarpEntry0 = depthWarpLUT[lutIndex0];
    if (lutIndex0 == lutIndex1 ||
        (depthWarpEntry0.flags & CLOD_AVBOIT_VBOIT_DEPTH_WARP_FLAG_FILTER_TO_NEXT) == 0u)
    {
        return depthWarpEntry0.warpedSliceCoordinate;
    }

    const CLodAVBOITDepthWarpLUTEntry depthWarpEntry1 = depthWarpLUT[lutIndex1];
    return lerp(
        depthWarpEntry0.warpedSliceCoordinate,
        depthWarpEntry1.warpedSliceCoordinate,
        saturate(lutSampleCoordinate - (float)lutIndex0));
}

float ComputeBaseDepthSliceCoordinate(CLodAVBOITConfig config, float depth)
{
    const float depthRange = max(config.viewFarDepth - config.viewNearDepth, 1.0e-5f);
    const float normalizedDepth = saturate((depth - config.viewNearDepth) / depthRange);
    const float depthExponent = max(config.depthDistributionExponent, 1.0e-4f);
    const float distributedDepth = pow(normalizedDepth, depthExponent);
    const uint domainSliceCount = max(config.virtualSliceCount, max(config.sliceCount, 1u));
    return distributedDepth * (float)(domainSliceCount - 1u);
}

float ComputeDepthSliceCoordinate(CLodAVBOITConfig config, float depth)
{
    const float baseSliceCoordinate = ComputeBaseDepthSliceCoordinate(config, depth);
    if (config.depthWarpLUTSRVDescriptorIndex == 0xFFFFFFFFu || config.virtualSliceCount == 0u)
    {
        return baseSliceCoordinate;
    }

    StructuredBuffer<CLodAVBOITDepthWarpLUTEntry> depthWarpLUT =
        ResourceDescriptorHeap[config.depthWarpLUTSRVDescriptorIndex];
    return SampleDepthWarpLUT(depthWarpLUT, ComputeDepthWarpLUTSampleCoordinate(config, baseSliceCoordinate));
}

float ComputeLookupSliceCoordinate(CLodAVBOITConfig config, float sliceCoordinate)
{
    return clamp(
        sliceCoordinate - config.lookupDepthBiasInSlices,
        0.0f,
        (float)(max(config.sliceCount, 1u) - 1u));
}

float3 SampleIntegratedTransmittanceAtSliceCoordinate(
    Texture2DArray<float4> integratedTransmittanceTexture,
    CLodAVBOITConfig config,
    OitViewConstants perFrameBuffer,
    uint2 pixel,
    float sliceCoordinate)
{
    if (config.sliceCount == 0u ||
        config.lowResolutionWidth == 0u ||
        config.lowResolutionHeight == 0u ||
        OitViewScreenResX(perFrameBuffer) == 0u ||
        OitViewScreenResY(perFrameBuffer) == 0u)
    {
        return 1.0f.xxx;
    }

    const float2 uv = (float2(pixel) + 0.5f) /
        float2((float)OitViewScreenResX(perFrameBuffer), (float)OitViewScreenResY(perFrameBuffer));
    const float lookupSliceCoordinate = ComputeLookupSliceCoordinate(config, sliceCoordinate);
    const uint sliceIndex = min((uint)floor(lookupSliceCoordinate), config.sliceCount - 1u);
    const float sliceLerpFactor = saturate(lookupSliceCoordinate - (float)sliceIndex);
    const float3 previousTransmittance = sliceIndex == 0u
        ? 1.0f.xxx
        : integratedTransmittanceTexture.SampleLevel(g_linearClamp, float3(uv, (float)(sliceIndex - 1u)), 0.0f).rgb;
    const float3 currentTransmittance = integratedTransmittanceTexture.SampleLevel(
        g_linearClamp,
        float3(uv, (float)sliceIndex),
        0.0f).rgb;
    return lerp(previousTransmittance, currentTransmittance, sliceLerpFactor);
}

#endif // CLOD_AVBOIT_VBOIT_COMMON_HLSLI
