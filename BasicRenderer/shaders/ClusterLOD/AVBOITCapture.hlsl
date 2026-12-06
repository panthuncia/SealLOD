#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "host/clod_material_raster.hlsli"
#include "include/visibilityPacking.hlsli"
#include "include/clodResolveCommon.hlsli"
#include "host/clod_scene.hlsli"
#include "include/oit/oitFragment.hlsli"
#include "CLodShaders/include/clodTransparentSurface.hlsli"
#include "host/oit_shading.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRasterizationRootConstants.h"

[shader("pixel")]
#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
void AVBOITCapturePSMain(VisBufferPSInput input, bool isFrontFace : SV_IsFrontFace)
#else
void AVBOITCapturePSMain(VisBufferPSInput input, bool isFrontFace : SV_IsFrontFace, uint primID : SV_PrimitiveID)
#endif
{
    ConstantBuffer<ClodFrameConstants> perFrameBuffer = ClodHostFrameConstants();
    StructuredBuffer<ClodViewRasterInfo> viewRasterInfoBuffer = ResourceDescriptorHeap[CLOD_RASTER_VIEW_RASTER_INFO_BUFFER_DESCRIPTOR_INDEX];
    StructuredBuffer<CLodAVBOITConfig> configBuffer = ResourceDescriptorHeap[CLOD_RASTER_AVBOIT_VBOIT_CONFIG_DESCRIPTOR_INDEX];

#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
    const ClodViewRasterInfo viewRasterInfo = viewRasterInfoBuffer[input.viewID];
#else
    const ClodViewRasterInfo viewRasterInfo = viewRasterInfoBuffer[input.viewID];
#endif
    const CLodAVBOITConfig config = configBuffer[0];
#if defined(CLOD_AVBOIT_VBOIT_OCCUPANCY_ONLY)
    if (viewRasterInfo.opaqueVisibilitySRVDescriptorIndex == 0xFFFFFFFFu ||
        config.virtualSliceCount == 0u ||
        config.occupancyUAVDescriptorIndex == 0xFFFFFFFFu ||
        config.occupancySliceMaskUAVDescriptorIndex == 0xFFFFFFFFu)
#else
    if (viewRasterInfo.opaqueVisibilitySRVDescriptorIndex == 0xFFFFFFFFu ||
        config.sliceCount == 0u ||
        config.occupancyUAVDescriptorIndex == 0xFFFFFFFFu ||
        config.scalarExtinctionUAVDescriptorIndex == 0xFFFFFFFFu ||
        config.chromaticExtinctionUAVDescriptorIndex == 0xFFFFFFFFu)
#endif
    {
        return;
    }

    const uint2 rasterPixel = input.position.xy;
    if (rasterPixel.x < viewRasterInfo.scissorMinX ||
        rasterPixel.y < viewRasterInfo.scissorMinY ||
        rasterPixel.x >= viewRasterInfo.scissorMaxX ||
        rasterPixel.y >= viewRasterInfo.scissorMaxY)
    {
        return;
    }

#if defined(CLOD_AVBOIT_LOW_RES_RASTER)
    const uint2 lowPixel = rasterPixel;
    const uint2 pixel = min(
        rasterPixel * CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR +
            CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR / 2u,
        uint2(perFrameBuffer.screenResX - 1u, perFrameBuffer.screenResY - 1u));
#else
    const uint2 pixel = rasterPixel;
#endif

#if defined(PSO_ALPHA_TEST)
#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
    ClodHostAlphaTest(input.rasterMaterial, input.texcoord);
#else
    ClodHostAlphaTest(input.rasterMaterial, input.texcoord);
#endif
#endif

    Texture2D<uint64_t> opaqueVisibility =
        ResourceDescriptorHeap[NonUniformResourceIndex(viewRasterInfo.opaqueVisibilitySRVDescriptorIndex)];
    const uint64_t opaqueVisKey = opaqueVisibility[pixel];
    if (opaqueVisKey != 0xFFFFFFFFFFFFFFFFu)
    {
        float opaqueDepth;
        uint opaqueClusterIndex;
        uint opaquePrimID;
        UnpackVisKey(opaqueVisKey, opaqueDepth, opaqueClusterIndex, opaquePrimID);
        if (input.linearDepth >= opaqueDepth)
        {
            return;
        }
    }

    ClodHostSurface sample;
#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
    if (!ClodLoadTransparentSurface(input, pixel, !isFrontFace, sample))
#else
    if (!ClodLoadTransparentSurface(input, pixel, !isFrontFace, primID, sample))
#endif
    {
        return;
    }

    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const ClodCamera mainCamera = cameras[perFrameBuffer.mainCameraIndex];

    OitShadingPoint shadingPoint;
    OitHostPrepareShadingPoint(sample, mainCamera, pixel, isFrontFace, shadingPoint);

    const float alpha = saturate(OitHostAlpha(shadingPoint));
    if (alpha <= 0.0f)
    {
        return;
    }

#if !defined(CLOD_AVBOIT_LOW_RES_RASTER)
    const uint2 lowPixel = pixel / CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR;
#endif
    if (lowPixel.x >= config.lowResolutionWidth || lowPixel.y >= config.lowResolutionHeight)
    {
        return;
    }

#if defined(CLOD_AVBOIT_VBOIT_OCCUPANCY_ONLY)
    OitWriteOccupancy(config, lowPixel, sample.linearDepth);
    return;
#endif

#if defined(CLOD_AVBOIT_LOW_RES_RASTER)
    const float lowResolutionPixelCoverage = 1.0f;
#else
    const float lowResolutionPixelCoverage = rcp((float)(
        CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR *
        CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR));
#endif
    OitCaptureExtinction(config, lowPixel, sample.linearDepth, alpha, OitHostAlbedo(shadingPoint), lowResolutionPixelCoverage);
}
