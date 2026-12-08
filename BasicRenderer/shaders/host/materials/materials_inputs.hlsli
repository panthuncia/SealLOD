#ifndef HOST_MATERIALS_INPUTS_HLSLI
#define HOST_MATERIALS_INPUTS_HLSLI

// BasicRenderer's rows and frame for the materials module's input evaluation (MaterialsShaders/include/materialInputs.hlsli).
// The rows are the material table's (Builtin::PerMaterialOpenPBRDataBuffer, Materials::Rows::Slab); the frame
// is PerFrameBuffer's and the main camera's. Readers declare those resources (every material evaluation and shading pass
// already does).

#include "include/structs.hlsli"
#include "include/cbuffers.hlsli"
#include "Common/defines.h"
#include "include/vertex.hlsli"
#include "include/materialFlags.hlsli"
#include "include/materialBindingSpan.hlsli"
#include "include/parallax.hlsli"
#include "include/gammaCorrection.hlsli"
#include "include/constants.hlsli"
#include "include/dynamicSwizzle.hlsli"
#include "include/materialTextureBinding.hlsli"
#include "include/outputTypes.hlsli"
#include "include/waveIntrinsicsHelpers.hlsli"

OpenPBRMaterialInfo MaterialsHostLoadOpenPBRRow(uint row)
{
    StructuredBuffer<OpenPBRMaterialInfo> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialOpenPBRDataBuffer)];
    return rows[row];
}

SlabMaterialInfo MaterialsHostLoadSlabRow(uint slot)
{
    StructuredBuffer<SlabMaterialInfo> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Rows::Slab)];
    return rows[slot];
}

struct MaterialsHostFrame
{
    float3 cameraPositionWS;
    uint parallaxOcclusionMappingEnabled;
    float objectParallaxHeightScale;
    float heightFadeStartDistance;
    float heightFadeEndDistance;
};

MaterialsHostFrame MaterialsHostLoadFrame()
{
    ConstantBuffer<PerFrameBuffer> perFrameBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    MaterialsHostFrame frame;
    frame.cameraPositionWS = cameras[perFrameBuffer.mainCameraIndex].positionWorldSpace.xyz;
    frame.parallaxOcclusionMappingEnabled = perFrameBuffer.parallaxOcclusionMappingEnabled;
    frame.objectParallaxHeightScale = perFrameBuffer.objectParallaxHeightScale;
    frame.heightFadeStartDistance = perFrameBuffer.heightFadeStartDistance;
    frame.heightFadeEndDistance = perFrameBuffer.heightFadeEndDistance;
    return frame;
}

#endif // HOST_MATERIALS_INPUTS_HLSLI
