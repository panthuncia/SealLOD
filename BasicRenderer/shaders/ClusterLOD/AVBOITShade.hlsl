// Transparent fragments lie anywhere in front of the opaque surface: read the light grid's forward runs (lightGrid.hlsli).
#define LIGHT_GRID_FORWARD 1
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/lighting.hlsli"
#include "include/clodResolveCommon.hlsli"
#include "host/clod_scene.hlsli"
#include "include/utilities.hlsli"
#include "host/clod_material_raster.hlsli"
#include "include/visibilityPacking.hlsli"
#include "include/oit/oitFragment.hlsli"
#include "CLodShaders/include/clodTransparentSurface.hlsli"
#include "host/oit_shading.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRasterizationRootConstants.h"

struct AVBOITShadeOutput
{
    float4 accumulation : SV_Target0;
    float4 normalization : SV_Target1;
    float4 shadingExtinction : SV_Target2;
};

AVBOITShadeOutput MakeAVBOITShadeOutput(float4 accumulation, float4 normalization, float4 shadingExtinction)
{
    AVBOITShadeOutput output;
    output.accumulation = accumulation;
    output.normalization = normalization;
    output.shadingExtinction = shadingExtinction;
    return output;
}

[shader("pixel")]
#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
AVBOITShadeOutput AVBOITShadePSMain(VisBufferPSInput input, bool isFrontFace : SV_IsFrontFace)
#else
AVBOITShadeOutput AVBOITShadePSMain(VisBufferPSInput input, bool isFrontFace : SV_IsFrontFace, uint primID : SV_PrimitiveID)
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
    if (viewRasterInfo.opaqueVisibilitySRVDescriptorIndex == 0xFFFFFFFFu ||
        config.shadingTransmittanceSRVDescriptorIndex == 0xFFFFFFFFu ||
        config.sliceCount == 0u)
    {
        return MakeAVBOITShadeOutput(0.0f.xxxx, 0.0f.xxxx, 0.0f.xxxx);
    }

    const uint2 pixel = input.position.xy;
    if (pixel.x < viewRasterInfo.scissorMinX ||
        pixel.y < viewRasterInfo.scissorMinY ||
        pixel.x >= viewRasterInfo.scissorMaxX ||
        pixel.y >= viewRasterInfo.scissorMaxY)
    {
        return MakeAVBOITShadeOutput(0.0f.xxxx, 0.0f.xxxx, 0.0f.xxxx);
    }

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
            return MakeAVBOITShadeOutput(0.0f.xxxx, 0.0f.xxxx, 0.0f.xxxx);
        }
    }

    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const ClodCamera mainCamera = cameras[perFrameBuffer.mainCameraIndex];

    OitShadingPoint shadingPoint;
    float linearDepth;
    {
        ClodHostSurface sample;
#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
        if (!ClodLoadTransparentSurface(input, pixel, !isFrontFace, sample))
#else
        if (!ClodLoadTransparentSurface(input, pixel, !isFrontFace, primID, sample))
#endif
        {
            return MakeAVBOITShadeOutput(0.0f.xxxx, 0.0f.xxxx, 0.0f.xxxx);
        }

        linearDepth = ClodHostSurfaceLinearDepth(sample);
        OitHostPrepareShadingPoint(sample, mainCamera, pixel, isFrontFace, shadingPoint);
    }

    const float alpha = saturate(OitHostAlpha(shadingPoint));
    if (alpha <= 0.0f)
    {
        return MakeAVBOITShadeOutput(0.0f.xxxx, 0.0f.xxxx, 0.0f.xxxx);
    }

    float3 transmittance;
    if (!OitShadeTransmittance(config, perFrameBuffer, pixel, linearDepth, transmittance))
    {
        return MakeAVBOITShadeOutput(0.0f.xxxx, 0.0f.xxxx, 0.0f.xxxx);
    }

    const float3 lighting = OitHostShade(shadingPoint, mainCamera, perFrameBuffer);
    float4 accumulation;
    float4 normalization;
    float4 shadingExtinction;
    OitShadeOutputs(alpha, OitHostAlbedo(shadingPoint), transmittance, lighting, accumulation, normalization, shadingExtinction);
    return MakeAVBOITShadeOutput(accumulation, normalization, shadingExtinction);
}
