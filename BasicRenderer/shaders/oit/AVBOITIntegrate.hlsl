#include "host/oit_view.hlsli"
#include "OitShaders/include/avboitTypes.hlsli"
#include "include/outputTypes.hlsli"
#include "include/debugPayload.hlsli"
#include "OitShaders/include/avboitCommon.hlsli"
#include "host/oit_shading.hlsli"
#include "oit/rootConstants/avboitIntegrateRootConstants.h"

bool IsAVBOITDebugOutput(uint outputType)
{
    return outputType == OIT_DEBUG_MODE_VBOIT_TRANSMITTANCE ||
        outputType == OIT_DEBUG_MODE_VBOIT_COVERAGE ||
        outputType == OIT_DEBUG_MODE_VBOIT_ZERO_SLICE ||
        outputType == OIT_DEBUG_MODE_VBOIT_VIRTUAL_SLICE_COUNT ||
        outputType == OIT_DEBUG_MODE_VBOIT_PHYSICAL_SLICE_COUNT ||
        outputType == OIT_DEBUG_MODE_VBOIT_FITTED_VIRTUAL_SLICE_COUNT ||
        outputType == OIT_DEBUG_MODE_VBOIT_OCCUPIED_VIRTUAL_SLICE_COUNT ||
        outputType == OIT_DEBUG_MODE_VBOIT_DEPTH_DISTRIBUTION_EXPONENT;
}

float GetNormalizedDepthDistributionExponent(CLodAVBOITConfig config)
{
    const float exponentRange =
        CLOD_AVBOIT_VBOIT_MAX_DEPTH_DISTRIBUTION_EXPONENT -
        CLOD_AVBOIT_VBOIT_MIN_DEPTH_DISTRIBUTION_EXPONENT;
    if (exponentRange <= 1.0e-5f)
    {
        return 0.0f;
    }

    return saturate(
        (config.depthDistributionExponent - CLOD_AVBOIT_VBOIT_MIN_DEPTH_DISTRIBUTION_EXPONENT) /
        exponentRange);
}

uint2 GetAVBOITDebugPayload(
    uint outputType,
    CLodAVBOITConfig config,
    CLodAVBOITFitState fitState,
    float transmittance,
    float coverage,
    uint zeroTransmittanceSlice,
    uint occupiedPhysicalSliceCount)
{
    switch (outputType)
    {
        case OIT_DEBUG_MODE_VBOIT_TRANSMITTANCE:
            return OitHostPackDebugFloat1(transmittance);
        case OIT_DEBUG_MODE_VBOIT_COVERAGE:
            return OitHostPackDebugFloat1(saturate(coverage));
        case OIT_DEBUG_MODE_VBOIT_ZERO_SLICE:
        {
            const float normalizedZeroSlice = zeroTransmittanceSlice >= config.sliceCount || config.sliceCount <= 1u
                ? 1.0f
                : (float)zeroTransmittanceSlice / (float)(config.sliceCount - 1u);
            return OitHostPackDebugFloat1(normalizedZeroSlice);
        }
        case OIT_DEBUG_MODE_VBOIT_VIRTUAL_SLICE_COUNT:
            return OitHostPackDebugFloat1((float)config.virtualSliceCount / (float)CLOD_AVBOIT_VBOIT_DEFAULT_VIRTUAL_SLICE_COUNT);
        case OIT_DEBUG_MODE_VBOIT_PHYSICAL_SLICE_COUNT:
            return OitHostPackDebugFloat1((float)occupiedPhysicalSliceCount / (float)max(config.sliceCount, 1u));
        case OIT_DEBUG_MODE_VBOIT_FITTED_VIRTUAL_SLICE_COUNT:
            return OitHostPackDebugFloat1((float)fitState.fittedVirtualSliceCount / (float)CLOD_AVBOIT_VBOIT_DEFAULT_VIRTUAL_SLICE_COUNT);
        case OIT_DEBUG_MODE_VBOIT_OCCUPIED_VIRTUAL_SLICE_COUNT:
            return OitHostPackDebugFloat1((float)fitState.occupiedVirtualSliceCount / (float)CLOD_AVBOIT_VBOIT_DEFAULT_VIRTUAL_SLICE_COUNT);
        case OIT_DEBUG_MODE_VBOIT_DEPTH_DISTRIBUTION_EXPONENT:
            return OitHostPackDebugFloat1(GetNormalizedDepthDistributionExponent(config));
        default:
            return OIT_DEBUG_NO_PAYLOAD;
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CLodAVBOITIntegrateCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    ConstantBuffer<OitViewConstants> perFrameBuffer = OitHostViewConstants();
    OitShadingContext oitContext = OitHostLoadShadingContext();
    StructuredBuffer<CLodAVBOITConfig> configBuffer =
        ResourceDescriptorHeap[CLOD_AVBOIT_VBOIT_INTEGRATE_CONFIG_DESCRIPTOR_INDEX];
    StructuredBuffer<CLodAVBOITFitState> fitStateBuffer =
        ResourceDescriptorHeap[CLOD_AVBOIT_VBOIT_INTEGRATE_FIT_STATE_DESCRIPTOR_INDEX];
    const CLodAVBOITConfig config = configBuffer[0];
    const CLodAVBOITFitState fitState = fitStateBuffer[0];

    if (config.sliceCount == 0u ||
        dispatchThreadId.x >= config.lowResolutionWidth ||
        dispatchThreadId.y >= config.lowResolutionHeight ||
        config.occupancyUAVDescriptorIndex == 0xFFFFFFFFu ||
        config.coverageUAVDescriptorIndex == 0xFFFFFFFFu ||
        config.occupancySliceMaskUAVDescriptorIndex == 0xFFFFFFFFu ||
        config.scalarExtinctionUAVDescriptorIndex == 0xFFFFFFFFu ||
        config.chromaticExtinctionUAVDescriptorIndex == 0xFFFFFFFFu ||
        config.integratedTransmittanceUAVDescriptorIndex == 0xFFFFFFFFu ||
        config.zeroTransmittanceSliceUAVDescriptorIndex == 0xFFFFFFFFu)
    {
        return;
    }

    RWTexture2DArray<uint> scalarExtinctionTexture = ResourceDescriptorHeap[config.scalarExtinctionUAVDescriptorIndex];
    RWTexture2DArray<uint> chromaticExtinctionTexture = ResourceDescriptorHeap[config.chromaticExtinctionUAVDescriptorIndex];
    RWTexture2D<float> occupancyTexture = ResourceDescriptorHeap[config.occupancyUAVDescriptorIndex];
    RWTexture2D<float> coverageTexture = ResourceDescriptorHeap[config.coverageUAVDescriptorIndex];
    RWTexture2D<uint> occupancySliceMaskTexture = ResourceDescriptorHeap[config.occupancySliceMaskUAVDescriptorIndex];
    RWTexture2DArray<float4> integratedTransmittanceTexture = ResourceDescriptorHeap[config.integratedTransmittanceUAVDescriptorIndex];
    RWTexture2D<uint> zeroTransmittanceSliceTexture = ResourceDescriptorHeap[config.zeroTransmittanceSliceUAVDescriptorIndex];
    const uint2 lowPixel = dispatchThreadId.xy;
    const bool lowTileOccupied = occupancyTexture[lowPixel] > 0.0f;
    const uint lowTileSliceMask = occupancySliceMaskTexture[lowPixel];
    const uint occupiedPhysicalSliceCount = countbits(lowTileSliceMask);
    uint zeroTransmittanceSlice = zeroTransmittanceSliceTexture[lowPixel];

    if (!lowTileOccupied || lowTileSliceMask == 0u)
    {
        if (IsAVBOITDebugOutput(OitHostDebugMode(oitContext)))
        {
            RWTexture2D<uint2> debugVisTex = OitHostDebugTarget();
            const uint2 payload = GetAVBOITDebugPayload(
                OitHostDebugMode(oitContext),
                config,
                fitState,
                1.0f,
                0.0f,
                config.sliceCount,
                0u);
            const uint2 renderResolution = uint2(OitViewScreenResX(perFrameBuffer), OitViewScreenResY(perFrameBuffer));
            const uint2 tileMin = lowPixel * CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR;
            const uint2 tileMax = min(
                tileMin + uint2(CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR, CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR),
                renderResolution);
            [loop]
            for (uint fullY = tileMin.y; fullY < tileMax.y; ++fullY)
            {
                [loop]
                for (uint fullX = tileMin.x; fullX < tileMax.x; ++fullX)
                {
                    OitHostWriteDebugPixel(debugVisTex, uint2(fullX, fullY), payload);
                }
            }
        }
        return;
    }

    const float zeroTransmittanceThreshold = clamp(config.zeroTransmittanceThreshold, 0.0f, 1.0f);
    const uint firstOccupiedSlice = (uint)firstbitlow(lowTileSliceMask);
    const uint lastOccupiedSlice = (uint)firstbithigh(lowTileSliceMask);
    float3 cumulativeTransmittance = 1.0f.xxx;
    [loop]
    for (uint leadingSliceIndex = 0u; leadingSliceIndex < firstOccupiedSlice; ++leadingSliceIndex)
    {
        integratedTransmittanceTexture[uint3(lowPixel, leadingSliceIndex)] = float4(cumulativeTransmittance, 1.0f);
    }

    [loop]
    for (uint sliceIndex = firstOccupiedSlice; sliceIndex <= lastOccupiedSlice; ++sliceIndex)
    {
        const uint sliceBit = 1u << sliceIndex;
        if ((lowTileSliceMask & sliceBit) == 0u)
        {
            integratedTransmittanceTexture[uint3(lowPixel, sliceIndex)] = float4(cumulativeTransmittance, 1.0f);
            continue;
        }

        const float scalarOpticalDepth = (float)scalarExtinctionTexture[uint3(lowPixel, sliceIndex)] /
            CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE;
        const uint3 chromaticQuantizedOpticalDepth = uint3(
            chromaticExtinctionTexture[uint3(lowPixel, GetChromaticExtinctionSliceIndex(config, sliceIndex, 0u))],
            chromaticExtinctionTexture[uint3(lowPixel, GetChromaticExtinctionSliceIndex(config, sliceIndex, 1u))],
            chromaticExtinctionTexture[uint3(lowPixel, GetChromaticExtinctionSliceIndex(config, sliceIndex, 2u))]);
        const float3 chromaticOpticalDepth = float3(chromaticQuantizedOpticalDepth) /
            CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE;
        cumulativeTransmittance *= exp(-(scalarOpticalDepth.xxx + chromaticOpticalDepth));

        if (zeroTransmittanceThreshold > 0.0f &&
            max(cumulativeTransmittance.r, max(cumulativeTransmittance.g, cumulativeTransmittance.b)) <= zeroTransmittanceThreshold)
        {
            cumulativeTransmittance = 0.0f.xxx;
            zeroTransmittanceSliceTexture[lowPixel] = sliceIndex;
            zeroTransmittanceSlice = sliceIndex;
            integratedTransmittanceTexture[uint3(lowPixel, sliceIndex)] = float4(0.0f.xxx, 1.0f);
            [loop]
            for (uint remainingSliceIndex = sliceIndex + 1u; remainingSliceIndex < config.sliceCount; ++remainingSliceIndex)
            {
                integratedTransmittanceTexture[uint3(lowPixel, remainingSliceIndex)] = float4(0.0f.xxx, 1.0f);
            }
            break;
        }

        integratedTransmittanceTexture[uint3(lowPixel, sliceIndex)] = float4(cumulativeTransmittance, 1.0f);
    }

    [loop]
    for (uint trailingSliceIndex = lastOccupiedSlice + 1u; trailingSliceIndex < config.sliceCount; ++trailingSliceIndex)
    {
        integratedTransmittanceTexture[uint3(lowPixel, trailingSliceIndex)] = float4(cumulativeTransmittance, 1.0f);
    }

    const float cumulativeTransmittanceLuma = GetAVBOITLuma(cumulativeTransmittance);
    coverageTexture[lowPixel] = 1.0f - cumulativeTransmittanceLuma;

    if (IsAVBOITDebugOutput(OitHostDebugMode(oitContext)))
    {
        const float coverage = 1.0f - cumulativeTransmittanceLuma;
        RWTexture2D<uint2> debugVisTex = OitHostDebugTarget();
        const uint2 payload = GetAVBOITDebugPayload(
            OitHostDebugMode(oitContext),
            config,
            fitState,
            cumulativeTransmittanceLuma,
            coverage,
            zeroTransmittanceSlice,
            occupiedPhysicalSliceCount);
        const uint2 renderResolution = uint2(OitViewScreenResX(perFrameBuffer), OitViewScreenResY(perFrameBuffer));
        const uint2 tileMin = lowPixel * CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR;
        const uint2 tileMax = min(
            tileMin + uint2(CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR, CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR),
            renderResolution);
        [loop]
        for (uint fullY = tileMin.y; fullY < tileMax.y; ++fullY)
        {
            [loop]
            for (uint fullX = tileMin.x; fullX < tileMax.x; ++fullX)
            {
                OitHostWriteDebugPixel(debugVisTex, uint2(fullX, fullY), payload);
            }
        }
    }
}