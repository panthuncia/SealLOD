#ifndef BR_OIT_SHADING_HLSLI
#define BR_OIT_SHADING_HLSLI

// BasicRenderer's implementation of the transparency host shading interface (host/oit_shading.hlsli). Every name is a
// macro over BasicRenderer's own lighting code, so a transparent fragment compiles exactly the code it did when the
// passes called that code directly. The surface is BR's resolve sample (ClodShadingSample), the shading point BR's
// FragmentInfo, the context BR's PerFrameBuffer and the debug views BR's OUTPUT_* values on Builtin::DebugVisualization.
//
// The names are macros over BR code, which this file includes: lighting.hlsli (lightFragmentColor,
// DirectLightingOptionsFromRoot) for OitHostShade, utilities.hlsli (FillFragmentInfoDirect) for
// OitHostPrepareShadingPoint, outputTypes.hlsli and debugPayload.hlsli for the debug names. A provider's shader includes
// nothing of BR's for them.

#include "include/lighting.hlsli"
#include "include/utilities.hlsli"
#include "include/outputTypes.hlsli"
#include "include/debugPayload.hlsli"

#define OitSurface ClodShadingSample
#define OitShadingPoint FragmentInfo
#define OitCamera Camera
#define OitShadingContext ConstantBuffer<PerFrameBuffer>

#define OitHostLoadShadingContext() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)]

// A transparent fragment is lit as a transparent surface without screen-space AO.
#define OitHostPrepareShadingPoint(surface, camera, pixel, isFrontFace, outPoint) \
    { \
        outPoint = (FragmentInfo)0; \
        outPoint.pixelCoords = float2(pixel); \
        outPoint.fragPosWorldSpace = (surface).positionWS; \
        outPoint.fragPosViewSpace = (surface).positionVS; \
        const float3 oitViewWS = normalize((camera).positionWorldSpace.xyz - (surface).positionWS); \
        FillFragmentInfoDirect( \
            outPoint, \
            (surface).materialInputs, \
            oitViewWS, \
            float2(pixel), \
            SCREEN_SPACE_AO_MODE_OFF, \
            true, \
            isFrontFace, \
            (surface).materialFlags); \
    }

#define OitHostAlpha(p) ((p).alpha)
#define OitHostAlbedo(p) ((p).albedo)

// DirectLightingOptionsFromRoot reads the calling pass's root constants 24/25 (see host/oit_shading.hlsli).
#define OitHostShade(p, camera, ctx) \
    lightFragmentColor( \
        p, \
        camera, \
        (ctx).activeEnvironmentIndex, \
        ResourceDescriptorIndex(Builtin::Environment::InfoBuffer), \
        DirectLightingOptionsFromRoot())

#define OitHostDebugMode(ctx) ((ctx).outputType)

#define OIT_DEBUG_MODE_NODE_COUNT OUTPUT_TRANSPARENT_NODE_COUNT
#define OIT_DEBUG_MODE_DEPTH_COMPLEXITY OUTPUT_TRANSPARENT_DEPTH_COMPLEXITY
#define OIT_DEBUG_MODE_RESOLVED_SAMPLE_COUNT OUTPUT_TRANSPARENT_RESOLVED_SAMPLE_COUNT
#define OIT_DEBUG_MODE_VBOIT_TRANSMITTANCE OUTPUT_TRANSPARENT_VBOIT_TRANSMITTANCE
#define OIT_DEBUG_MODE_VBOIT_COVERAGE OUTPUT_TRANSPARENT_VBOIT_COVERAGE
#define OIT_DEBUG_MODE_VBOIT_ZERO_SLICE OUTPUT_TRANSPARENT_VBOIT_ZERO_SLICE
#define OIT_DEBUG_MODE_VBOIT_VIRTUAL_SLICE_COUNT OUTPUT_TRANSPARENT_VBOIT_VIRTUAL_SLICE_COUNT
#define OIT_DEBUG_MODE_VBOIT_PHYSICAL_SLICE_COUNT OUTPUT_TRANSPARENT_VBOIT_PHYSICAL_SLICE_COUNT
#define OIT_DEBUG_MODE_VBOIT_FITTED_VIRTUAL_SLICE_COUNT OUTPUT_TRANSPARENT_VBOIT_FITTED_VIRTUAL_SLICE_COUNT
#define OIT_DEBUG_MODE_VBOIT_OCCUPIED_VIRTUAL_SLICE_COUNT OUTPUT_TRANSPARENT_VBOIT_OCCUPIED_VIRTUAL_SLICE_COUNT
#define OIT_DEBUG_MODE_VBOIT_DEPTH_DISTRIBUTION_EXPONENT OUTPUT_TRANSPARENT_VBOIT_DEPTH_DISTRIBUTION_EXPONENT

#define OitHostDebugTarget() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::DebugVisualization)]

#define OitHostWriteDebugPixel WriteDebugPixel
#define OitHostPackDebugUint PackDebugUint
#define OitHostPackDebugFloat1 PackDebugFloat1
#define OitHostPackDebugFloat3 PackDebugFloat3
#define OIT_DEBUG_NO_PAYLOAD uint2(DEBUG_SENTINEL, DEBUG_SENTINEL)

#endif // BR_OIT_SHADING_HLSLI
