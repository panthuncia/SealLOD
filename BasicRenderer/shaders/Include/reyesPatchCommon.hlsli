#ifndef __REYES_PATCH_COMMON_HLSLI__
#define __REYES_PATCH_COMMON_HLSLI__

// BasicRenderer's fixed Reyes displacement, terrain heights (the terrain RVT, else the direct terrain sample), behind the CLod
// displacement interface (include/materials/clodHostDisplacement.hlsli), and the displacement settings content shares. Content
// displaces only through its program (clodProgramDisplacement.hlsli; stage 14b): the object height atlas, triplanar height and
// material height maps were deleted in stage 14d. The patch geometry and camera-derivative helpers it
// builds on are CLod's (include/clod/clodReyesPatch*.hlsli), included where their text used to be so the preprocessed order
// is unchanged.

#include "include/dynamicSwizzle.hlsli"
#include "include/materialTextureBinding.hlsli"
#include "include/materials/terrainMaterial.hlsli"
#include "include/clodReyesTransition.hlsli"
#include "CLodShaders/include/clodScene.hlsli"

#include "CLodShaders/include/clodReyesPatch.hlsli"

float ReyesGeometricDisplacementGlobalScale(uint materialFlags)
{
    ConstantBuffer<PerFrameBuffer> perFrameBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return (materialFlags & MATERIAL_TERRAIN) != 0u
        ? max(perFrameBuffer.terrainReyesDisplacementScale, 0.0f)
        : max(perFrameBuffer.objectReyesDisplacementScale, 0.0f);
}

float ReyesGeometricDisplacementGlobalScale(MaterialInfo materialInfo)
{
    return ReyesGeometricDisplacementGlobalScale(materialInfo.materialFlags);
}

float ReyesGeometricDisplacementGlobalScale(MaterialEvalInfo materialInfo)
{
    return ReyesGeometricDisplacementGlobalScale(materialInfo.materialFlags);
}

bool ReyesGeometricDisplacementEnabled(MaterialInfo materialInfo)
{
    if (materialInfo.geometricDisplacementEnabled == 0u)
    {
        return false;
    }

    if ((materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u)
    {
        return true;
    }

    return (materialInfo.materialFlags & MATERIAL_GEOMETRIC_DISPLACEMENT) != 0u &&
        (materialInfo.materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u;
}

bool ReyesGeometricDisplacementEnabled(MaterialEvalInfo materialInfo)
{
    if (materialInfo.geometricDisplacementEnabled == 0u)
    {
        return false;
    }

    if ((materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u)
    {
        return true;
    }

    return (materialInfo.materialFlags & MATERIAL_GEOMETRIC_DISPLACEMENT) != 0u &&
        (materialInfo.materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u;
}

float ReyesGeometricDisplacementMagnitude(MaterialInfo materialInfo)
{
    if (!ReyesGeometricDisplacementEnabled(materialInfo))
    {
        return 0.0f;
    }

    return max(abs(materialInfo.geometricDisplacementMin), abs(materialInfo.geometricDisplacementMax)) *
        ReyesGeometricDisplacementGlobalScale(materialInfo);
}

float ReyesGeometricDisplacementMagnitude(MaterialEvalInfo materialInfo)
{
    if (!ReyesGeometricDisplacementEnabled(materialInfo))
    {
        return 0.0f;
    }

    return max(abs(materialInfo.geometricDisplacementMin), abs(materialInfo.geometricDisplacementMax)) *
        ReyesGeometricDisplacementGlobalScale(materialInfo);
}

#include "CLodShaders/include/clodReyesPatchCamera.hlsli"

#include "CLodShaders/include/clodReyesPatchScreenDerivatives.hlsli"

bool ReyesEstimateTerrainDerivativesFromPatch(
    ClodCullingCamera camera,
    float3 position0WS,
    float3 position1WS,
    float3 position2WS,
    out float3 dpdxWS,
    out float3 dpdyWS)
{
    dpdxWS = 0.0f.xxx;
    dpdyWS = 0.0f.xxx;

    float2 dTerrainDx;
    float2 dTerrainDy;
    const bool valid = ReyesEstimateFloat2DerivativesFromPatch(
        camera,
        position0WS,
        position1WS,
        position2WS,
        TerrainXYFromWorldPosition(position0WS),
        TerrainXYFromWorldPosition(position1WS),
        TerrainXYFromWorldPosition(position2WS),
        dTerrainDx,
        dTerrainDy);
    if (!valid)
    {
        return false;
    }

    dpdxWS = float3(dTerrainDx.x, 0.0f, -dTerrainDx.y);
    dpdyWS = float3(dTerrainDy.x, 0.0f, -dTerrainDy.y);
    return all(isfinite(dpdxWS)) && all(isfinite(dpdyWS));
}

void ReyesApplyGeometricDisplacement3(
    MaterialEvalInfo materialInfo,
    inout float3 position0OS,
    inout float3 position1OS,
    inout float3 position2OS,
    float3 position0WS,
    float3 position1WS,
    float3 position2WS,
    float3 normal0OS,
    float3 normal1OS,
    float3 normal2OS,
    ClodCullingCamera camera,
    float reyesFadeStartDistance,
    float reyesFadeEndDistance)
{
    if (!ReyesGeometricDisplacementEnabled(materialInfo))
    {
        return;
    }

    // Terrain only: content displaces through its program.
    if ((materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u)
    {
        float3 terrainDpdx0WS;
        float3 terrainDpdy0WS;
        float3 terrainDpdx1WS;
        float3 terrainDpdy1WS;
        float3 terrainDpdx2WS;
        float3 terrainDpdy2WS;
        ReyesEstimateStableTerrainDerivatives(camera, position0OS, terrainDpdx0WS, terrainDpdy0WS);
        ReyesEstimateStableTerrainDerivatives(camera, position1OS, terrainDpdx1WS, terrainDpdy1WS);
        ReyesEstimateStableTerrainDerivatives(camera, position2OS, terrainDpdx2WS, terrainDpdy2WS);

        float height0;
        float height1;
        float height2;
        TerrainSampleGeometricHeightRvtOnlyOrDirectFallback3(
            materialInfo.terrainSetIndex,
            position0OS,
            position1OS,
            position2OS,
            terrainDpdx0WS,
            terrainDpdy0WS,
            terrainDpdx1WS,
            terrainDpdy1WS,
            terrainDpdx2WS,
            terrainDpdy2WS,
            height0,
            height1,
            height2);

        const float displacementScale = ReyesGeometricDisplacementGlobalScale(materialInfo);
        position0OS += normalize(normal0OS) *
            (lerp(materialInfo.geometricDisplacementMin, materialInfo.geometricDisplacementMax, saturate(height0)) *
            displacementScale *
            CLodReyesDisplacementFade(reyesFadeStartDistance, reyesFadeEndDistance, camera, position0WS));
        position1OS += normalize(normal1OS) *
            (lerp(materialInfo.geometricDisplacementMin, materialInfo.geometricDisplacementMax, saturate(height1)) *
            displacementScale *
            CLodReyesDisplacementFade(reyesFadeStartDistance, reyesFadeEndDistance, camera, position1WS));
        position2OS += normalize(normal2OS) *
            (lerp(materialInfo.geometricDisplacementMin, materialInfo.geometricDisplacementMax, saturate(height2)) *
            displacementScale *
            CLodReyesDisplacementFade(reyesFadeStartDistance, reyesFadeEndDistance, camera, position2WS));
    }
}

void ReyesEvaluateDisplacedPatchTriangle(
    MaterialInfo materialInfo,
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
    sourceBary0 = ReyesComposeSourceBarycentricsPoint(patchBary0, domain0, domain1, domain2);
    sourceBary1 = ReyesComposeSourceBarycentricsPoint(patchBary1, domain0, domain1, domain2);
    sourceBary2 = ReyesComposeSourceBarycentricsPoint(patchBary2, domain0, domain1, domain2);

    patchPosition0 = ReyesInterpolateFloat3Precise(sourcePosition0, sourcePosition1, sourcePosition2, sourceBary0);
    patchPosition1 = ReyesInterpolateFloat3Precise(sourcePosition0, sourcePosition1, sourcePosition2, sourceBary1);
    patchPosition2 = ReyesInterpolateFloat3Precise(sourcePosition0, sourcePosition1, sourcePosition2, sourceBary2);

    if (displacementEnabled)
    {
        const float3 patchNormal0 = normalize(ReyesInterpolateFloat3Precise(sourceNormal0, sourceNormal1, sourceNormal2, sourceBary0));
        const float3 patchNormal1 = normalize(ReyesInterpolateFloat3Precise(sourceNormal0, sourceNormal1, sourceNormal2, sourceBary1));
        const float3 patchNormal2 = normalize(ReyesInterpolateFloat3Precise(sourceNormal0, sourceNormal1, sourceNormal2, sourceBary2));

        // Terrain only: content displaces through its program.
        if ((materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u)
        {
            float3 terrainDpdx0WS;
            float3 terrainDpdy0WS;
            float3 terrainDpdx1WS;
            float3 terrainDpdy1WS;
            float3 terrainDpdx2WS;
            float3 terrainDpdy2WS;
            ReyesEstimateStableTerrainDerivatives(camera, patchPosition0, terrainDpdx0WS, terrainDpdy0WS);
            ReyesEstimateStableTerrainDerivatives(camera, patchPosition1, terrainDpdx1WS, terrainDpdy1WS);
            ReyesEstimateStableTerrainDerivatives(camera, patchPosition2, terrainDpdx2WS, terrainDpdy2WS);

            float height0;
            float height1;
            float height2;
            TerrainSampleGeometricHeightRvtOnlyOrDirectFallback3(
                materialInfo.terrainSetIndex,
                patchPosition0,
                patchPosition1,
                patchPosition2,
                terrainDpdx0WS,
                terrainDpdy0WS,
                terrainDpdx1WS,
                terrainDpdy1WS,
                terrainDpdx2WS,
                terrainDpdy2WS,
                height0,
                height1,
                height2);
            const float3 patchPosition0WS = mul(float4(patchPosition0, 1.0f), objectModelMatrix).xyz;
            const float3 patchPosition1WS = mul(float4(patchPosition1, 1.0f), objectModelMatrix).xyz;
            const float3 patchPosition2WS = mul(float4(patchPosition2, 1.0f), objectModelMatrix).xyz;
            patchPosition0 += patchNormal0 * lerp(materialInfo.geometricDisplacementMin, materialInfo.geometricDisplacementMax, saturate(height0)) *
                ReyesGeometricDisplacementGlobalScale(materialInfo) *
                CLodReyesDisplacementFade(reyesFadeStartDistance, reyesFadeEndDistance, camera, patchPosition0WS);
            patchPosition1 += patchNormal1 * lerp(materialInfo.geometricDisplacementMin, materialInfo.geometricDisplacementMax, saturate(height1)) *
                ReyesGeometricDisplacementGlobalScale(materialInfo) *
                CLodReyesDisplacementFade(reyesFadeStartDistance, reyesFadeEndDistance, camera, patchPosition1WS);
            patchPosition2 += patchNormal2 * lerp(materialInfo.geometricDisplacementMin, materialInfo.geometricDisplacementMax, saturate(height2)) *
                ReyesGeometricDisplacementGlobalScale(materialInfo) *
                CLodReyesDisplacementFade(reyesFadeStartDistance, reyesFadeEndDistance, camera, patchPosition2WS);
        }
    }
}

void ReyesEvaluateDisplacedPatchTriangle(
    MaterialInfo materialInfo,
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
    sourceBary0 = ReyesComposeSourceBarycentricsPoint(patchBary0, domain0, domain1, domain2);
    sourceBary1 = ReyesComposeSourceBarycentricsPoint(patchBary1, domain0, domain1, domain2);
    sourceBary2 = ReyesComposeSourceBarycentricsPoint(patchBary2, domain0, domain1, domain2);

    patchPosition0 = ReyesInterpolateFloat3Precise(sourcePosition0, sourcePosition1, sourcePosition2, sourceBary0);
    patchPosition1 = ReyesInterpolateFloat3Precise(sourcePosition0, sourcePosition1, sourcePosition2, sourceBary1);
    patchPosition2 = ReyesInterpolateFloat3Precise(sourcePosition0, sourcePosition1, sourcePosition2, sourceBary2);

    if (displacementEnabled)
    {
        const float3 patchNormal0 = normalize(ReyesInterpolateFloat3Precise(sourceNormal0, sourceNormal1, sourceNormal2, sourceBary0));
        const float3 patchNormal1 = normalize(ReyesInterpolateFloat3Precise(sourceNormal0, sourceNormal1, sourceNormal2, sourceBary1));
        const float3 patchNormal2 = normalize(ReyesInterpolateFloat3Precise(sourceNormal0, sourceNormal1, sourceNormal2, sourceBary2));
        // Terrain only (the direct terrain height at the base mip): content displaces through its program.
        if ((materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u && ReyesGeometricDisplacementEnabled(materialInfo))
        {
            const float scale = ReyesGeometricDisplacementGlobalScale(materialInfo);
            const float height0 = saturate(TerrainSampleGeometricHeightDirect(materialInfo.terrainSetIndex, patchPosition0));
            const float height1 = saturate(TerrainSampleGeometricHeightDirect(materialInfo.terrainSetIndex, patchPosition1));
            const float height2 = saturate(TerrainSampleGeometricHeightDirect(materialInfo.terrainSetIndex, patchPosition2));
            patchPosition0 += normalize(patchNormal0) * (lerp(materialInfo.geometricDisplacementMin, materialInfo.geometricDisplacementMax, height0) * scale);
            patchPosition1 += normalize(patchNormal1) * (lerp(materialInfo.geometricDisplacementMin, materialInfo.geometricDisplacementMax, height1) * scale);
            patchPosition2 += normalize(patchNormal2) * (lerp(materialInfo.geometricDisplacementMin, materialInfo.geometricDisplacementMax, height2) * scale);
        }
    }
}

#endif // __REYES_PATCH_COMMON_HLSLI__
