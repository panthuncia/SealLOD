#ifndef BR_CLOD_HOST_DISPLACEMENT_HLSLI
#define BR_CLOD_HOST_DISPLACEMENT_HLSLI

// BasicRenderer's implementation of the CLod displacement interface (CLodHost/clod_material_displacement.hlsli). BR displaces by
// material height maps, object triplanar height and terrain heights (the terrain RVT, else the direct terrain sample): the
// arithmetic is reyesPatchCommon.hlsli's, which these forward to unchanged.

#include "include/structs.hlsli"
#include "include/reyesPatchCommon.hlsli"
#include "include/materials/clodHostRasterMaterial.hlsli"
#include "CLodShaders/include/clodMaterialSlot.hlsli"

// What Reyes holds for a patch's material while it splits, dices or rasterizes. CLod passes it back without reading it.
struct ClodHostDisplacementMaterial
{
    MaterialInfo info;
};

// Distances from the camera over which displacement fades out (start: full, end: none): BR's frame settings.
float ClodHostDisplacementFadeStart()
{
    ConstantBuffer<PerFrameBuffer> frame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return frame.heightFadeStartDistance;
}

float ClodHostDisplacementFadeEnd()
{
    ConstantBuffer<PerFrameBuffer> frame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return frame.heightFadeEndDistance;
}

// BR's material row behind a displacement material, for BR-only diagnostics compiled into CLod passes (the object height
// atlas telemetry in reyesPatchRaster.hlsl). CLod logic never reads it.
#define ClodHostDisplacementMaterialInfo(material) ((material).info)

ClodHostDisplacementMaterial ClodHostLoadDisplacementMaterial(uint rasterMaterial)
{
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    ClodHostDisplacementMaterial material;
    material.info = materials[rasterMaterial];
    return material;
}

bool ClodHostDisplacementEnabled(ClodHostDisplacementMaterial material)
{
    return ReyesGeometricDisplacementEnabled(material.info);
}

// The largest object-space offset the material can displace a point by.
float ClodHostDisplacementMagnitude(ClodHostDisplacementMaterial material)
{
    return ReyesGeometricDisplacementMagnitude(material.info);
}

// The UV set displacement samples. A patch whose page has fewer sets is not displaced.
uint ClodHostDisplacementUvSet(ClodHostDisplacementMaterial material)
{
    return material.info.heightUvSetIndex;
}

// A patch micro-triangle's corners: composes patchBary through the patch domain into source barycentrics, interpolates the
// source triangle, and displaces along the interpolated normal when displacementEnabled. The view-dependent form chooses the
// height mip and fades displacement with distance from the camera.
void ClodHostDisplacePatchTriangle(
    ClodHostDisplacementMaterial material,
    bool displacementEnabled,
    ClodCullingCamera camera,
    float reyesFadeStartDistance,
    float reyesFadeEndDistance,
    row_major matrix objectModelMatrix,
    float patchDepth,
    float3 sourcePosition0,
    float3 sourcePosition1,
    float3 sourcePosition2,
    float3 sourceNormal0,
    float3 sourceNormal1,
    float3 sourceNormal2,
    float2 sourceUv0,
    float2 sourceUv1,
    float2 sourceUv2,
    float3 domain0,
    float3 domain1,
    float3 domain2,
    float3 patchBary0,
    float3 patchBary1,
    float3 patchBary2,
    out float3 sourceBary0,
    out float3 sourceBary1,
    out float3 sourceBary2,
    out float3 patchPosition0,
    out float3 patchPosition1,
    out float3 patchPosition2)
{
    ReyesEvaluateDisplacedPatchTriangle(
        material.info,
        displacementEnabled,
        camera,
        reyesFadeStartDistance,
        reyesFadeEndDistance,
        objectModelMatrix,
        patchDepth,
        sourcePosition0,
        sourcePosition1,
        sourcePosition2,
        sourceNormal0,
        sourceNormal1,
        sourceNormal2,
        sourceUv0,
        sourceUv1,
        sourceUv2,
        domain0,
        domain1,
        domain2,
        patchBary0,
        patchBary1,
        patchBary2,
        sourceBary0,
        sourceBary1,
        sourceBary2,
        patchPosition0,
        patchPosition1,
        patchPosition2);
}

// The view-independent form: the height map's base mip, no fade.
void ClodHostDisplacePatchTriangle(
    ClodHostDisplacementMaterial material,
    bool displacementEnabled,
    float3 sourcePosition0,
    float3 sourcePosition1,
    float3 sourcePosition2,
    float3 sourceNormal0,
    float3 sourceNormal1,
    float3 sourceNormal2,
    float2 sourceUv0,
    float2 sourceUv1,
    float2 sourceUv2,
    float3 domain0,
    float3 domain1,
    float3 domain2,
    float3 patchBary0,
    float3 patchBary1,
    float3 patchBary2,
    out float3 sourceBary0,
    out float3 sourceBary1,
    out float3 sourceBary2,
    out float3 patchPosition0,
    out float3 patchPosition1,
    out float3 patchPosition2)
{
    ReyesEvaluateDisplacedPatchTriangle(
        material.info,
        displacementEnabled,
        sourcePosition0,
        sourcePosition1,
        sourcePosition2,
        sourceNormal0,
        sourceNormal1,
        sourceNormal2,
        sourceUv0,
        sourceUv1,
        sourceUv2,
        domain0,
        domain1,
        domain2,
        patchBary0,
        patchBary1,
        patchBary2,
        sourceBary0,
        sourceBary1,
        sourceBary2,
        patchPosition0,
        patchPosition1,
        patchPosition2);
}

#endif // BR_CLOD_HOST_DISPLACEMENT_HLSLI
