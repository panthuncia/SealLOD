#ifndef BR_CLOD_HOST_DISPLACEMENT_HLSLI
#define BR_CLOD_HOST_DISPLACEMENT_HLSLI

// BasicRenderer's implementation of the CLod displacement interface (CLodHost/clod_material_displacement.hlsli). Terrain displaces
// by its heights (the terrain RVT, else the direct terrain sample; reyesPatchCommon.hlsli's arithmetic, which these forward to).
// Content (every row but terrain) displaces only through its material program's displacement output, once the program table
// marks it live (clodProgramDisplacement.hlsli; only in passes compiled with the host's displacement variant,
// MATERIALS_DISPLACEMENT_DISPATCH). Until then it is not displaced (stage 14b). The fixed object height atlas path went in 14d.
// A live row's switch, bound and UV set come from its program displacement entry (clodProgramDisplacementEntry.hlsli; OP6.4):
// only the fixed path, terrain, reads the material row.

#include "include/structs.hlsli"
#include "include/reyesPatchCommon.hlsli"
#include "include/materials/clodHostRasterMaterial.hlsli"
#include "CLodShaders/include/clodMaterialSlot.hlsli"
#include "include/materials/clodProgramDisplacement.hlsli"
#include "include/materials/clodProgramDisplacementEntry.hlsli"

// What Reyes holds for a patch's material while it splits, dices or rasterizes. CLod passes it back without reading it.
struct ClodHostDisplacementMaterial
{
    MaterialInfo info;       // the fixed path's material row (terrain); zero for a row that displaces through its program
    uint programCase;        // the displacement dispatch's case of the row's program; 0: not displaced (terrain: its heights)
    uint programInstanceRow; // the program table's instance row
    uint programUvSet;       // the UV set the program's displacement slice reads
    float programBound;      // the largest program displacement, object units, before the renderer's scale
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

// Every pass reads the row's program displacement entry, so the culling, splitting and dicing passes agree on it with the
// displacing passes (only those evaluate the program, with the dispatch). Terrain rows are never bound to a program: theirs is
// 0, and they read the material row.
ClodHostDisplacementMaterial ClodHostLoadDisplacementMaterial(uint rasterMaterial)
{
    ClodHostDisplacementMaterial material;
    const ClodProgramDisplacement program = ClodLoadProgramDisplacement(rasterMaterial);
    material.programCase = program.caseId;
    material.programInstanceRow = program.instanceRow;
    material.programUvSet = program.uvSet;
    material.programBound = program.bound;
    material.info = (MaterialInfo)0;
    if (program.caseId == 0u)
    {
        StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
        material.info = materials[rasterMaterial];
    }
    return material;
}

// Whether the fixed path displaces the row: terrain only. Content displaces through its program (stage 14b).
bool ClodHostDisplacesFixed(ClodHostDisplacementMaterial material)
{
    return material.programCase == 0u && (material.info.materialFlags & MATERIAL_TERRAIN) != 0u;
}

bool ClodHostDisplacementEnabled(ClodHostDisplacementMaterial material)
{
    return material.programCase != 0u || (ClodHostDisplacesFixed(material) && ReyesGeometricDisplacementEnabled(material.info));
}

// The largest object-space offset the material can displace a point by.
float ClodHostDisplacementMagnitude(ClodHostDisplacementMaterial material)
{
    if (material.programCase != 0u)
    {
        return material.programBound * ClodProgramDisplacementScale();
    }
    return ClodHostDisplacesFixed(material) ? ReyesGeometricDisplacementMagnitude(material.info) : 0.0f;
}

// The UV set displacement samples. A patch whose page has fewer sets is not displaced.
uint ClodHostDisplacementUvSet(ClodHostDisplacementMaterial material)
{
    return material.programCase != 0u ? material.programUvSet : material.info.heightUvSetIndex;
}

#if defined(MATERIALS_DISPLACEMENT_DISPATCH)
// The program path of ClodHostDisplacePatchTriangle: the fixed path's corners (ReyesEvaluateDisplacedPatchTriangle), each
// displaced by the program's value (clodProgramDisplacement.hlsli). fadeOut false: the view-independent form (no fade).
void ClodHostProgramDisplacePatchTriangle(
    ClodHostDisplacementMaterial material,
    bool fadeOut,
    ClodCullingCamera camera,
    float reyesFadeStartDistance,
    float reyesFadeEndDistance,
    row_major matrix objectModelMatrix,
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
    sourceBary0 = ReyesComposeSourceBarycentricsPoint(patchBary0, domain0, domain1, domain2);
    sourceBary1 = ReyesComposeSourceBarycentricsPoint(patchBary1, domain0, domain1, domain2);
    sourceBary2 = ReyesComposeSourceBarycentricsPoint(patchBary2, domain0, domain1, domain2);

    patchPosition0 = ReyesInterpolateFloat3Precise(sourcePosition0, sourcePosition1, sourcePosition2, sourceBary0);
    patchPosition1 = ReyesInterpolateFloat3Precise(sourcePosition0, sourcePosition1, sourcePosition2, sourceBary1);
    patchPosition2 = ReyesInterpolateFloat3Precise(sourcePosition0, sourcePosition1, sourcePosition2, sourceBary2);

    const float3 patchNormal0 = normalize(ReyesInterpolateFloat3Precise(sourceNormal0, sourceNormal1, sourceNormal2, sourceBary0));
    const float3 patchNormal1 = normalize(ReyesInterpolateFloat3Precise(sourceNormal0, sourceNormal1, sourceNormal2, sourceBary1));
    const float3 patchNormal2 = normalize(ReyesInterpolateFloat3Precise(sourceNormal0, sourceNormal1, sourceNormal2, sourceBary2));
    const float2 patchUv0 = ReyesInterpolateFloat2Precise(sourceUv0, sourceUv1, sourceUv2, sourceBary0);
    const float2 patchUv1 = ReyesInterpolateFloat2Precise(sourceUv0, sourceUv1, sourceUv2, sourceBary1);
    const float2 patchUv2 = ReyesInterpolateFloat2Precise(sourceUv0, sourceUv1, sourceUv2, sourceBary2);
    const float3 patchPosition0WS = mul(float4(patchPosition0, 1.0f), objectModelMatrix).xyz;
    const float3 patchPosition1WS = mul(float4(patchPosition1, 1.0f), objectModelMatrix).xyz;
    const float3 patchPosition2WS = mul(float4(patchPosition2, 1.0f), objectModelMatrix).xyz;

    const MaterialsInstanceRow row = ClodProgramDisplacementRow(material.programInstanceRow);
    const uint uvSet = material.programUvSet;
    const float scale = ClodProgramDisplacementScale();
    const float value0 = ClodProgramDisplacementValue(material.programCase, MaterialsHostMakePoint(material.programInstanceRow, row.program,
        patchPosition0, patchNormal0, patchPosition0WS, objectModelMatrix, uvSet, patchUv0), row);
    const float value1 = ClodProgramDisplacementValue(material.programCase, MaterialsHostMakePoint(material.programInstanceRow, row.program,
        patchPosition1, patchNormal1, patchPosition1WS, objectModelMatrix, uvSet, patchUv1), row);
    const float value2 = ClodProgramDisplacementValue(material.programCase, MaterialsHostMakePoint(material.programInstanceRow, row.program,
        patchPosition2, patchNormal2, patchPosition2WS, objectModelMatrix, uvSet, patchUv2), row);
    const float fade0 = fadeOut ? CLodReyesDisplacementFade(reyesFadeStartDistance, reyesFadeEndDistance, camera, patchPosition0WS) : 1.0f;
    const float fade1 = fadeOut ? CLodReyesDisplacementFade(reyesFadeStartDistance, reyesFadeEndDistance, camera, patchPosition1WS) : 1.0f;
    const float fade2 = fadeOut ? CLodReyesDisplacementFade(reyesFadeStartDistance, reyesFadeEndDistance, camera, patchPosition2WS) : 1.0f;
    patchPosition0 = ClodProgramDisplaceCorner(patchPosition0, patchNormal0, value0, scale, fade0);
    patchPosition1 = ClodProgramDisplaceCorner(patchPosition1, patchNormal1, value1, scale, fade1);
    patchPosition2 = ClodProgramDisplaceCorner(patchPosition2, patchNormal2, value2, scale, fade2);
}
#endif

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
#if defined(MATERIALS_DISPLACEMENT_DISPATCH)
    if (displacementEnabled && material.programCase != 0u)
    {
        ClodHostProgramDisplacePatchTriangle(material, true, camera, reyesFadeStartDistance, reyesFadeEndDistance, objectModelMatrix,
            sourcePosition0, sourcePosition1, sourcePosition2, sourceNormal0, sourceNormal1, sourceNormal2, sourceUv0, sourceUv1,
            sourceUv2, domain0, domain1, domain2, patchBary0, patchBary1, patchBary2, sourceBary0, sourceBary1, sourceBary2,
            patchPosition0, patchPosition1, patchPosition2);
        return;
    }
#endif
    ReyesEvaluateDisplacedPatchTriangle(
        material.info,
        displacementEnabled && ClodHostDisplacesFixed(material),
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
#if defined(MATERIALS_DISPLACEMENT_DISPATCH)
    // No model matrix or camera here: the point's world position is its object position (only inputs reading positions see it).
    if (displacementEnabled && material.programCase != 0u)
    {
        const ClodCullingCamera noCamera = (ClodCullingCamera)0;
        const row_major float4x4 identity = float4x4(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
        ClodHostProgramDisplacePatchTriangle(material, false, noCamera, 0.0f, 0.0f, identity, sourcePosition0, sourcePosition1,
            sourcePosition2, sourceNormal0, sourceNormal1, sourceNormal2, sourceUv0, sourceUv1, sourceUv2, domain0, domain1, domain2,
            patchBary0, patchBary1, patchBary2, sourceBary0, sourceBary1, sourceBary2, patchPosition0, patchPosition1, patchPosition2);
        return;
    }
#endif
    ReyesEvaluateDisplacedPatchTriangle(
        material.info,
        displacementEnabled && ClodHostDisplacesFixed(material),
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
