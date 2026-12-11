#ifndef __CLOD_RESOLVE_COMMON_HLSLI__
#define __CLOD_RESOLVE_COMMON_HLSLI__

// CLod's visibility buffer resolve as BR evaluates it: the geometry fetch (clod/clodFetch.hlsli), then BR's material
// evaluation (ClodEvaluateMaterial), into the resolve samples (clodResolveTypes.hlsli).

//#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "CLodShaders/include/clodScene.hlsli"
#include "include/skinningCommon.hlsli"
#include "Common/defines.h"
#include "include/cbuffers.hlsli"
#include "include/loadingUtils.hlsli"
#include "include/vertex.hlsli"
#include "include/utilities.hlsli"
#include "include/materials/terrainMaterial.hlsli"
#include "include/waveIntrinsicsHelpers.hlsli"
#include "include/visibilityPacking.hlsli"
#include "include/clodStructs.hlsli"
#include "include/clodPageAccess.hlsli"
#include "include/reyesPatchCommon.hlsli"
#include "include/sggxCommon.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/vertexLayout.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"

#define CLOD_COMPRESSED_POSITIONS 1u
#define CLOD_COMPRESSED_NORMALS 4u

#include "CLodShaders/include/clodFetch.hlsli"
// The fetch names its material by an opaque slot; BR's material row for it comes from BR's CLod host material file.
#include "CLodHost/clod_material.hlsli"
#include "include/clodResolveTypes.hlsli"
#include "include/clodResolveTerrainDerivatives.hlsli"
#include "include/clodMaterialUvs.hlsli"
#include "include/materials/clodNormalSpreadApply.hlsli"
#include "include/clodResolveVoxel.hlsli"
#include "include/materials/clodReyesDisplace.hlsli"

// The material row evaluation reads (utilities.hlsli's MaterialEvaluationInfo: compact under VISUTIL_USE_COMPACT_MATERIAL_EVAL).
typedef MaterialEvaluationInfo ClodResolveMaterialInfo;

// The geometry the materials module evaluates a material on (materials.geometry.v1), from CLod's fetch. dpdxWS/dpdyWS are the
// resolve's world derivatives (terrain may replace the fetch's).
MaterialGeometrySample ClodMaterialGeometry(ClodGeometrySample geo, float3 dpdxWS, float3 dpdyWS)
{
    MaterialGeometrySample sample;
    sample.positionWS = geo.positionWS;
    sample.dpdxWS = dpdxWS;
    sample.dpdyWS = dpdyWS;
    sample.positionOS = geo.posOS;
    sample.dpdxOS = geo.dpdxOS;
    sample.dpdyOS = geo.dpdyOS;
    sample.normalWS = geo.normalWS;
    sample.normalOS = geo.normalOS;
    sample.tangentWS = geo.tangentWS;
    sample.normalMatrix = geo.normalMatrix;
    sample.vertexColor = geo.vertexColor;
    return sample;
}

// Whether the material reads world-space position derivatives, so the fetch should compute them.
bool CLodResolveNeedsWorldDerivatives(uint materialFlags)
{
    uint derivativeMaterialFlags = MATERIAL_NORMAL_MAP | MATERIAL_PARALLAX;
#if defined(PSO_TERRAIN) || defined(CLOD_RESOLVE_PATH_HIT)
    derivativeMaterialFlags |= MATERIAL_TERRAIN;
#endif
    return (materialFlags & derivativeMaterialFlags) != 0u;
}

// Displaces a Reyes micro-triangle's corners (ClodFetchSurfaceCorners) by the material's height, when the material has
// geometric displacement (clodReyesDisplace.hlsli). Terrain only: content displaces only through its program (stage 14b), as the
// dicing (clodHostDisplacement.hlsli ClodHostDisplacesFixed).
void CLodResolveDisplaceReyesPatch(
    ClodGeometrySample geo,
    ClodCamera cam,
    PerFrameBuffer perFrame,
    ClodResolveMaterialInfo materialInfo,
    MaterialEvalInfo reyesMaterialInfo,
    inout float3 patchPos0,
    inout float3 patchPos1,
    inout float3 patchPos2)
{
    ClodReyesDisplacePatch(geo, cam, perFrame,
        materialInfo.geometricDisplacementEnabled != 0u && (reyesMaterialInfo.materialFlags & MATERIAL_TERRAIN) != 0u,
        materialInfo.heightUvSetIndex, reyesMaterialInfo, patchPos0, patchPos1, patchPos2);
}

#if defined(PSO_TERRAIN) || defined(CLOD_RESOLVE_PATH_HIT)
// The terrain's surface at a geometry sample (terrainMaterial.hlsli; never MaterialInputs, Materials_Cutover.md C5). Terrain
// replaces the sample's world derivatives with ones from its tangent plane. isReyesPatch and useReyesGeometricNormal are the
// resolve's Reyes settings: a displaced patch blends in a coarser RVT normal.
TerrainSurface ClodEvaluateTerrain(
    inout ClodGeometrySample geo,
    ClodResolveMaterialInfo materialInfo,
    ClodCamera cam,
    bool isReyesPatch,
    bool useReyesGeometricNormal)
{
    float3 dpdx = geo.dpdxWS;
    float3 dpdy = geo.dpdyWS;
    const float3 worldNormal = geo.normalWS;
    if (!isReyesPatch)
    {
        float3 terrainDpdxWS;
        float3 terrainDpdyWS;
#if !defined(CLOD_RESOLVE_RAY_HIT) // This reprojects the camera ray through the pixel, which isn't this ray.
        if (CLodResolveEstimateTerrainTangentPlaneDerivatives(cam, geo.pixel, geo.winSize, geo.positionWS, worldNormal, terrainDpdxWS, terrainDpdyWS))
        {
            dpdx = terrainDpdxWS;
            dpdy = terrainDpdyWS;
        }
#endif
    }

    TerrainSurface surface = BrTerrainEvaluate(materialInfo.materialFlags, materialInfo.terrainSetIndex, geo.positionWS, dpdx, dpdy, worldNormal,
        geo.vertexColor);
    if (useReyesGeometricNormal && (materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u)
    {
        const float reyesTerrainNormalBlend = saturate(asfloat(VISBUF_REYES_TERRAIN_NORMAL_BLEND_AS_UINT));
        if (reyesTerrainNormalBlend > 1.0e-4f)
        {
            float3 lowFrequencyTerrainNormalTS;
            float3 lowFrequencyTerrainNormalWS;
            TerrainRvtMaterialSample rvtBaseSample = (TerrainRvtMaterialSample)0;
            rvtBaseSample.fallbackReason = surface.rvtFallbackReason;
            rvtBaseSample.requestedMip = surface.rvtRequestedMip;
            rvtBaseSample.local = surface.rvtLocal;
            rvtBaseSample.terrainClipCount = surface.rvtTerrainClipCount;
            if (TerrainRvtTrySampleNormalBiasedFromMaterialSample(
                materialInfo.terrainSetIndex,
                rvtBaseSample,
                geo.interpolatedNormalWS,
                VISBUF_REYES_TERRAIN_NORMAL_MIP_BIAS,
                lowFrequencyTerrainNormalTS,
                lowFrequencyTerrainNormalWS))
            {
                const float highFrequencyNormalLengthSq = dot(surface.normalWS, surface.normalWS);
                const float3 highFrequencyTerrainNormalWS = highFrequencyNormalLengthSq > 1.0e-8f
                    ? surface.normalWS * rsqrt(highFrequencyNormalLengthSq)
                    : worldNormal;
                surface.normalWS = normalize(lerp(highFrequencyTerrainNormalWS, lowFrequencyTerrainNormalWS, reyesTerrainNormalBlend));
            }
        }
    }

    // Stage 6 step 3: a coarse cluster's normal spread widens the roughness (clodNormalSpread.hlsli). Terrain has no coat.
    float noCoatRoughness = 0.0f;
    CLodApplyNormalSpread(geo, surface.roughness, surface.metallic, noCoatRoughness);

    geo.dpdxWS = dpdx;
    geo.dpdyWS = dpdy;
    return surface;
}
#endif

#if !defined(PSO_TERRAIN)
// Samples the material at a geometry sample. isReyesPatch, useReyesGeometricNormal and reyesObjectNormalMapBlend are the
// resolve's Reyes settings. Terrain is ClodEvaluateTerrain's.
MaterialInputs ClodEvaluateMaterial(
    inout ClodGeometrySample geo,
    ClodResolveMaterialInfo materialInfo,
    uint materialFlags,
    bool useReyesGeometricNormal,
    float reyesObjectNormalMapBlend,
    out float2 materialDebugUv,
    out float materialDebugUvValid,
    out float2 materialDebugUvDerivative)
{
    materialDebugUv = 0.0f.xx;
    materialDebugUvValid = 0.0f;
    materialDebugUvDerivative = 0.0f.xx;
    const float3 worldNormal = geo.normalWS;

    // The material is evaluated by the materials module on the geometry the fetch reconstructed (materials.geometry.v1); the
    // UV sets come from CLod's vertex layout, so the host fills them when the material reads any.
    const MaterialGeometrySample materialGeometry = ClodMaterialGeometry(geo, geo.dpdxWS, geo.dpdyWS);
#if defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
    const bool needsMaterialDebugUv = false;
#else
    const bool needsMaterialDebugUv = true;
#endif
    MaterialUvCache uvCache = (MaterialUvCache)0;
    MaterialUvBindings uvBindings;
    if (MaterialNeedsUvData(materialInfo, materialFlags, needsMaterialDebugUv))
    {
        BuildClodMaterialUvData(materialInfo, materialFlags, geo, uvCache, uvBindings);
    }
#if !defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
    if (uvCache.count > 0u)
    {
        materialDebugUv = uvCache.samples[0].uv;
        materialDebugUvValid = 1.0f;
        materialDebugUvDerivative = float2(
            length(uvCache.samples[0].dUVdx),
            length(uvCache.samples[0].dUVdy));
    }
#endif
    MaterialInputs materialInputs;
    MaterialEvaluateAtGeometry(materialGeometry, uvCache, uvBindings, materialInfo, materialFlags, materialInputs);

    if (useReyesGeometricNormal)
    {
        const float normalMapLengthSq = dot(materialInputs.normalWS, materialInputs.normalWS);
        const float3 materialNormalWS = normalMapLengthSq > 1.0e-8f
            ? materialInputs.normalWS * rsqrt(normalMapLengthSq)
            : worldNormal;
        materialInputs.normalWS = normalize(lerp(worldNormal, materialNormalWS, reyesObjectNormalMapBlend));
    }

    // Stage 6 step 3: a coarse cluster's normal spread widens the material's roughness (clodNormalSpread.hlsli).
    CLodApplyNormalSpread(geo, materialInputs);
    return materialInputs;
}
#endif

// Path hits resolve in pathTracingHit.hlsli: they have no visibility key, and this path reaches wave ops and Reyes.
#if !defined(CLOD_RESOLVE_PATH_HIT)
// Evaluates the material on a geometry sample ClodFetchVisKey filled under cam, finishing the fetch on the way: the material
// decides whether world derivatives are needed and how a Reyes patch is displaced and shaded (ClodFetchSurfaceCorners,
// ClodFetchSurface). Voxel samples come complete.
bool ResolveClodCommonSampleFromGeometry(inout ClodGeometrySample geo, ClodCamera cam, out ClodResolvedCommonSample sample)
{
    sample = (ClodResolvedCommonSample)0;
#if defined(PSO_CLOD_VOXEL)
    return ResolveClodVoxelCommonSample(geo, sample);
#else

#if defined(PSO_CLOD_REYES_PATCH)
    const bool isReyesPatch = true;
#else
    const bool isReyesPatch = false;
#endif

    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const uint materialDataIndex = ClodHostMaterialDataIndex(geo.materialSlot);
#if defined(VISUTIL_USE_COMPACT_MATERIAL_EVAL)
    StructuredBuffer<ClodResolveMaterialInfo> materialDataBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialEvalDataBuffer)];
#else
    StructuredBuffer<ClodResolveMaterialInfo> materialDataBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
#endif
#if defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL) && !defined(PSO_CLOD_REYES_PATCH)
    // Material evaluation loads the material just before sampling it: copied here, every field it reads was loaded here and
    // held through the triangle fetch, the barycentrics and the motion vector. Only the flags are needed before then.
#define CLOD_RESOLVE_LATE_MATERIAL_LOAD 1
    ClodResolveMaterialInfo materialInfo = (ClodResolveMaterialInfo)0;
    materialInfo.materialFlags = materialDataBuffer[materialDataIndex].materialFlags;
#else
    ClodResolveMaterialInfo materialInfo = materialDataBuffer[materialDataIndex];
#endif
    MaterialEvalInfo reyesMaterialInfo = (MaterialEvalInfo)0;
#if defined(VISUTIL_USE_COMPACT_MATERIAL_EVAL)
    reyesMaterialInfo = materialInfo;
#else
    reyesMaterialInfo.materialFlags = materialInfo.materialFlags;
    reyesMaterialInfo.heightMapIndex = materialInfo.heightMapIndex;
    reyesMaterialInfo.heightSamplerIndex = materialInfo.heightSamplerIndex;
    reyesMaterialInfo.heightMapScale = materialInfo.heightMapScale;
    reyesMaterialInfo.geometricDisplacementMin = materialInfo.geometricDisplacementMin;
    reyesMaterialInfo.geometricDisplacementMax = materialInfo.geometricDisplacementMax;
    reyesMaterialInfo.geometricDisplacementEnabled = materialInfo.geometricDisplacementEnabled;
    reyesMaterialInfo.terrainSetIndex = materialInfo.terrainSetIndex;
    reyesMaterialInfo.heightChannel = materialInfo.heightChannel;
    reyesMaterialInfo.heightUvSetIndex = materialInfo.heightUvSetIndex;
    reyesMaterialInfo.heightStreamingTextureID = materialInfo.heightStreamingTextureID;
    reyesMaterialInfo.reyesUvDensity = materialInfo.reyesUvDensity;
    reyesMaterialInfo.objectSurfaceTexelDensity = materialInfo.objectSurfaceTexelDensity;
    reyesMaterialInfo.objectSurfaceSamplingMode = materialInfo.objectSurfaceSamplingMode;
    reyesMaterialInfo.uvTransformLinearDelta = materialInfo.uvTransformLinearDelta;
    reyesMaterialInfo.uvTransformOffset = materialInfo.uvTransformOffset;
#endif
    uint materialFlags = materialInfo.materialFlags;
    const float reyesObjectNormalMapBlend = isReyesPatch
        ? saturate(asfloat(VISBUF_REYES_OBJECT_NORMAL_MAP_BLEND_AS_UINT))
        : 1.0f;
    const bool useReyesGeometricNormal = isReyesPatch && reyesObjectNormalMapBlend < 0.999f;
    if (isReyesPatch && reyesObjectNormalMapBlend <= 1.0e-4f)
    {
        materialFlags &= ~MATERIAL_NORMAL_MAP;
        materialInfo.materialFlags = materialFlags;
    }
    float3 evalPos0;
    float3 evalPos1;
    float3 evalPos2;
    ClodFetchSurfaceCorners(geo, evalPos0, evalPos1, evalPos2);

    // Only a Reyes patch variant displaces: the call is compiled out of the rest, so their passes (AVBOIT's raster, the deep
    // visibility resolve) need not declare what the displacement reads (clod.material.displacement and its terrain form).
#if defined(PSO_CLOD_REYES_PATCH)
    {
        CLodResolveDisplaceReyesPatch(
            geo,
            cam,
            perFrame,
            materialInfo,
            reyesMaterialInfo,
            evalPos0,
            evalPos1,
            evalPos2);

        if (materialInfo.geometricDisplacementEnabled != 0u)
        {
            materialFlags &= ~MATERIAL_PARALLAX;
            materialInfo.materialFlags = materialFlags;
        }
    }
#endif

    // The barycentrics, the surface, then the motion vector: the fetch reads the motion vector's inputs (the camera's
    // matrices, the object's previous transform, the previous position) before the material, so they aren't held across the
    // texture sampling.
    ClodFetchSurface(
        geo,
        cam,
        evalPos0,
        evalPos1,
        evalPos2,
        CLodResolveNeedsWorldDerivatives(materialFlags),
        useReyesGeometricNormal);

#if defined(CLOD_RESOLVE_LATE_MATERIAL_LOAD)
    materialInfo = materialDataBuffer[materialDataIndex];
    materialInfo.materialFlags = materialFlags;
#endif
    float2 materialDebugUv = 0.0f.xx;
    float materialDebugUvValid = 0.0f;
    float2 materialDebugUvDerivative = 0.0f.xx;
#if defined(MATERIAL_EVAL_RESOLVED_TEXTURE_TABLE)
    g_materialEvalResolvedTextureRow = materialDataIndex; // ResolveMaterialEvalTextureDescriptor
#endif
#if defined(PSO_TERRAIN)
    BrTerrainMaterial material;
    material.surface = ClodEvaluateTerrain(geo, materialInfo, cam, isReyesPatch, useReyesGeometricNormal);
#else
    MaterialInputs material = ClodEvaluateMaterial(
        geo,
        materialInfo,
        materialFlags,
        useReyesGeometricNormal,
        reyesObjectNormalMapBlend,
        materialDebugUv,
        materialDebugUvValid,
        materialDebugUvDerivative);
#endif
#if !defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
    const float3 reyesDebugSourceBarycentrics = geo.bary.m_lambda;
#endif

    sample.linearDepth = geo.linearDepth;
    sample.clusterIndex = geo.visibleClusterIndex;
    sample.meshletTriangleIndex = geo.triangleIndex;
    sample.meshletIndex = geo.meshletIndex;
    sample.geometryGroupIndex = geo.geometryGroupIndex;
    sample.positionWS = geo.positionWS;
    sample.positionVS = geo.positionVS;
    sample.normalWSBase = geo.normalWS;
#if !defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
    sample.normalOS = geo.normalOS;
#endif
    sample.vertexColor = geo.vertexColor;
#if !defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
    sample.materialDebugUv = materialDebugUv;
    sample.materialDebugUvValid = materialDebugUvValid;
    sample.materialDebugUvDerivative = materialDebugUvDerivative;
    sample.reyesDebugSourceBarycentrics = reyesDebugSourceBarycentrics;
#endif
    sample.dpdxWS = geo.dpdxWS;
    sample.dpdyWS = geo.dpdyWS;
    sample.motionVector = geo.motionVector;
    material.sourceObjectId = ClodFetchStableSceneId(geo);
    // Read after the sampling rather than through materialInfo, which would load them before it.
    material.sourceMaterialId = materialDataBuffer[materialDataIndex].sourceMaterialId;
    material.materialTableIndex = materialDataIndex;
#if !defined(PSO_TERRAIN)
    // The coat keeps the interpolated normal: no coat normal map is imported, and the base's does not bend it.
    material.coatNormalWS = normalize(geo.normalWS);
#endif
    material.semanticFamily = materialDataBuffer[materialDataIndex].semanticFamily;
    material.surfaceFlags = materialDataBuffer[materialDataIndex].surfaceFlags;
    material.diagnosticReason = materialDataBuffer[materialDataIndex].diagnosticReason;
#if defined(VISUTIL_DOUBLE_SIDED_GBUFFER_RESOLVE)
    if (geo.derivativesBackFacing)
    {
        sample.normalWSBase = -sample.normalWSBase;
#if !defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
        sample.normalOS = -sample.normalOS;
#endif
#if defined(PSO_TERRAIN)
        material.surface.normalWS = -material.surface.normalWS;
#else
        material.normalWS = -material.normalWS;
        material.coatNormalWS = -material.coatNormalWS;
#endif
    }
#endif
    sample.materialFlags = materialFlags;
#if defined(PSO_TERRAIN)
    sample.terrain = material;
#else
    sample.materialInputs = material;
#endif
#undef CLOD_RESOLVE_LATE_MATERIAL_LOAD
    return true;
#endif // PSO_CLOD_VOXEL
}

bool ResolveClodCommonSampleFromVisKeyWithFace(uint64_t vis, uint2 pixel, bool isBackface, out ClodResolvedCommonSample sample)
{
    sample = (ClodResolvedCommonSample)0;

    if (vis == 0xFFFFFFFFFFFFFFFF)
    {
        return false;
    }

    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    ClodCamera cam = cameras[perFrame.mainCameraIndex];

    ClodGeometrySample geo;
    if (!ClodFetchVisKey(vis, pixel, isBackface, cam, geo))
    {
        return false;
    }
    return ResolveClodCommonSampleFromGeometry(geo, cam, sample);
}

bool ResolveClodSampleFromVisKeyWithFace(uint64_t vis, uint2 pixel, bool isBackface, out ClodResolvedSample sample)
{
    sample = (ClodResolvedSample)0;

    ClodResolvedCommonSample resolvedSample;
    if (!ResolveClodCommonSampleFromVisKeyWithFace(vis, pixel, isBackface, resolvedSample))
    {
        return false;
    }

    sample.pixelCoords = pixel;
    sample.linearDepth = resolvedSample.linearDepth;
    sample.clusterIndex = resolvedSample.clusterIndex;
    sample.meshletTriangleIndex = resolvedSample.meshletTriangleIndex;
    sample.meshletIndex = resolvedSample.meshletIndex;
    sample.positionWS = resolvedSample.positionWS;
    sample.positionVS = resolvedSample.positionVS;
    sample.normalWSBase = resolvedSample.normalWSBase;
    sample.normalOS = resolvedSample.normalOS;
    sample.vertexColor = resolvedSample.vertexColor;
    sample.dpdxWS = resolvedSample.dpdxWS;
    sample.dpdyWS = resolvedSample.dpdyWS;
    sample.motionVector = resolvedSample.motionVector;
    sample.materialFlags = resolvedSample.materialFlags;
    CLOD_COPY_SAMPLE_MATERIAL(sample, resolvedSample);
    return true;
}

bool ResolveClodGBufferSampleFromVisKeyWithFace(uint64_t vis, uint2 pixel, bool isBackface, out ClodResolvedGBufferSample sample)
{
    sample = (ClodResolvedGBufferSample)0;

    ClodResolvedCommonSample resolvedSample;
    if (!ResolveClodCommonSampleFromVisKeyWithFace(vis, pixel, isBackface, resolvedSample))
    {
        return false;
    }

    sample.meshletIndex = resolvedSample.meshletIndex;
    sample.geometryGroupIndex = resolvedSample.geometryGroupIndex;
    sample.isVoxelPath = resolvedSample.isVoxelPath;
    sample.normalOS = resolvedSample.normalOS;
    sample.materialDebugUv = resolvedSample.materialDebugUv;
    sample.materialDebugUvValid = resolvedSample.materialDebugUvValid;
    sample.materialDebugUvDerivative = resolvedSample.materialDebugUvDerivative;
    sample.voxelDebugUvDensity = resolvedSample.voxelDebugUvDensity;
    sample.reyesDebugSourceBarycentrics = resolvedSample.reyesDebugSourceBarycentrics;
    sample.materialDebugFlags = resolvedSample.materialFlags;
    sample.motionVector = resolvedSample.motionVector;
    CLOD_COPY_SAMPLE_MATERIAL(sample, resolvedSample);
    return true;
}

bool ResolveClodShadingSampleFromVisKeyWithFace(uint64_t vis, uint2 pixel, bool isBackface, out ClodShadingSample sample)
{
    ClodResolvedSample resolvedSample;
    if (!ResolveClodSampleFromVisKeyWithFace(vis, pixel, isBackface, resolvedSample))
    {
        sample = (ClodShadingSample)0;
        return false;
    }

    sample.linearDepth = resolvedSample.linearDepth;
    sample.positionWS = resolvedSample.positionWS;
    sample.positionVS = resolvedSample.positionVS;
    sample.materialFlags = resolvedSample.materialFlags;
    CLOD_COPY_SAMPLE_MATERIAL(sample, resolvedSample);
    return true;
}

// The shading sample of a geometry sample (ResolveClodCommonSampleFromGeometry): BR's clod.material.resolve.v3 surface.
bool ResolveClodShadingSampleFromGeometry(inout ClodGeometrySample geo, ClodCamera cam, out ClodShadingSample sample)
{
    ClodResolvedCommonSample resolvedSample;
    if (!ResolveClodCommonSampleFromGeometry(geo, cam, resolvedSample))
    {
        sample = (ClodShadingSample)0;
        return false;
    }

    sample.linearDepth = resolvedSample.linearDepth;
    sample.positionWS = resolvedSample.positionWS;
    sample.positionVS = resolvedSample.positionVS;
    sample.materialFlags = resolvedSample.materialFlags;
    CLOD_COPY_SAMPLE_MATERIAL(sample, resolvedSample);
    return true;
}

bool ResolveClodShadingSampleFromVisKey(uint64_t vis, uint2 pixel, out ClodShadingSample sample)
{
    return ResolveClodShadingSampleFromVisKeyWithFace(vis, pixel, false, sample);
}

bool ResolveClodGBufferColorSampleFromVisKeyWithFace(uint64_t vis, uint2 pixel, bool isBackface, out ClodGBufferColorSample sample)
{
    ClodResolvedCommonSample resolvedSample;
    if (!ResolveClodCommonSampleFromVisKeyWithFace(vis, pixel, isBackface, resolvedSample))
    {
        sample = (ClodGBufferColorSample)0;
        return false;
    }

    sample.motionVector = resolvedSample.motionVector;
    CLOD_COPY_SAMPLE_MATERIAL(sample, resolvedSample);
    return true;
}

bool ResolveClodGBufferColorSampleFromVisKey(uint64_t vis, uint2 pixel, out ClodGBufferColorSample sample)
{
    return ResolveClodGBufferColorSampleFromVisKeyWithFace(vis, pixel, false, sample);
}

bool ResolveClodGBufferDebugSampleFromVisKeyWithFace(uint64_t vis, uint2 pixel, bool isBackface, out ClodGBufferDebugSample sample)
{
    ClodResolvedGBufferSample resolvedSample;
    if (!ResolveClodGBufferSampleFromVisKeyWithFace(vis, pixel, isBackface, resolvedSample))
    {
        sample = (ClodGBufferDebugSample)0;
        return false;
    }

    sample.meshletIndex = resolvedSample.meshletIndex;
    sample.geometryGroupIndex = resolvedSample.geometryGroupIndex;
    sample.isVoxelPath = resolvedSample.isVoxelPath;
    sample.normalOS = resolvedSample.normalOS;
    sample.materialDebugUv = resolvedSample.materialDebugUv;
    sample.materialDebugUvValid = resolvedSample.materialDebugUvValid;
    sample.materialDebugUvDerivative = resolvedSample.materialDebugUvDerivative;
    sample.voxelDebugUvDensity = resolvedSample.voxelDebugUvDensity;
    sample.reyesDebugSourceBarycentrics = resolvedSample.reyesDebugSourceBarycentrics;
    sample.materialDebugFlags = resolvedSample.materialDebugFlags;
    sample.motionVector = resolvedSample.motionVector;
    CLOD_COPY_SAMPLE_MATERIAL(sample, resolvedSample);
    return true;
}

bool ResolveClodGBufferDebugSampleFromVisKey(uint64_t vis, uint2 pixel, out ClodGBufferDebugSample sample)
{
    return ResolveClodGBufferDebugSampleFromVisKeyWithFace(vis, pixel, false, sample);
}

bool ResolveClodSampleFromVisKey(uint64_t vis, uint2 pixel, out ClodResolvedSample sample)
{
    return ResolveClodSampleFromVisKeyWithFace(vis, pixel, false, sample);
}
#endif // !CLOD_RESOLVE_PATH_HIT

#endif // __CLOD_RESOLVE_COMMON_HLSLI__
