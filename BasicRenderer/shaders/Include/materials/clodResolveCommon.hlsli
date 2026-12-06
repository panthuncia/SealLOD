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
#include "include/terrainCommon.hlsli"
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
#include "host/clod_material.hlsli"
#include "include/clodResolveTypes.hlsli"
#include "include/clodResolveTerrainDerivatives.hlsli"
#include "include/clodMaterialUvs.hlsli"
#include "include/clodNormalSpread.hlsli"
#include "include/clodResolveVoxel.hlsli"

#if defined(VISUTIL_USE_COMPACT_MATERIAL_EVAL)
typedef MaterialEvalInfo ClodResolveMaterialInfo;
#else
typedef MaterialInfo ClodResolveMaterialInfo;
#endif

// Whether the material reads world-space position derivatives, so the fetch should compute them.
bool CLodResolveNeedsWorldDerivatives(uint materialFlags)
{
    uint derivativeMaterialFlags = MATERIAL_NORMAL_MAP | MATERIAL_PARALLAX;
#if defined(PSO_TERRAIN) || defined(CLOD_RESOLVE_PATH_HIT)
    derivativeMaterialFlags |= MATERIAL_TERRAIN;
#endif
    return (materialFlags & derivativeMaterialFlags) != 0u;
}

// Displaces a Reyes micro-triangle's corners (ClodFetchReyesPatchPositions) by the material's height, when the material has
// geometric displacement.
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
    const ClodResolvedTriangle tri = geo.tri;
    const float3 sourcePatchBary0 = geo.sourcePatchBary0;
    const float3 sourcePatchBary1 = geo.sourcePatchBary1;
    const float3 sourcePatchBary2 = geo.sourcePatchBary2;

    if (materialInfo.geometricDisplacementEnabled != 0u)
    {
        ClodCullingCamera reyesCamera = (ClodCullingCamera)0;
        reyesCamera.positionWorldSpace = cam.positionWorldSpace;
        reyesCamera.projX = cam.projection._11;
        reyesCamera.projY = cam.projection._22;
        reyesCamera.zNear = cam.zNear;
        reyesCamera.isOrtho = cam.isOrtho ? 1u : 0u;
        reyesCamera.viewportWidth = float(cam.depthResX);
        reyesCamera.viewportHeight = float(cam.depthResY);
        reyesCamera.reyesDiceRatePixels = 1.0f;
        reyesCamera.viewRightWorld = float4(cam.viewInverse._11, cam.viewInverse._12, cam.viewInverse._13, 0.0f);
        reyesCamera.viewUpWorld = float4(cam.viewInverse._21, cam.viewInverse._22, cam.viewInverse._23, 0.0f);
        reyesCamera.viewForwardWorld = float4(cam.viewInverse._31, cam.viewInverse._32, cam.viewInverse._33, 0.0f);
        reyesCamera.viewProjection = mul(cam.view, cam.projection);
        const row_major matrix objectToView = mul(geo.obj.model, cam.view);
        const float patchDepth = max(
            (-mul(float4(tri.p0, 1.0f), objectToView).z
            + -mul(float4(tri.p1, 1.0f), objectToView).z
            + -mul(float4(tri.p2, 1.0f), objectToView).z) / 3.0f,
            max(cam.zNear, 1.0e-3f));
        const float2 heightUv0 = DecodeCompressedUV(geo.triIdx.x, materialInfo.heightUvSetIndex, geo.md);
        const float2 heightUv1 = DecodeCompressedUV(geo.triIdx.y, materialInfo.heightUvSetIndex, geo.md);
        const float2 heightUv2 = DecodeCompressedUV(geo.triIdx.z, materialInfo.heightUvSetIndex, geo.md);
        const float3 patchNormal0 = normalize(tri.n0 * sourcePatchBary0.x + tri.n1 * sourcePatchBary0.y + tri.n2 * sourcePatchBary0.z);
        const float3 patchNormal1 = normalize(tri.n0 * sourcePatchBary1.x + tri.n1 * sourcePatchBary1.y + tri.n2 * sourcePatchBary1.z);
        const float3 patchNormal2 = normalize(tri.n0 * sourcePatchBary2.x + tri.n1 * sourcePatchBary2.y + tri.n2 * sourcePatchBary2.z);
        const float2 patchUv0 = heightUv0 * sourcePatchBary0.x + heightUv1 * sourcePatchBary0.y + heightUv2 * sourcePatchBary0.z;
        const float2 patchUv1 = heightUv0 * sourcePatchBary1.x + heightUv1 * sourcePatchBary1.y + heightUv2 * sourcePatchBary1.z;
        const float2 patchUv2 = heightUv0 * sourcePatchBary2.x + heightUv1 * sourcePatchBary2.y + heightUv2 * sourcePatchBary2.z;
        const float3 patchPos0WS = mul(float4(patchPos0, 1.0f), geo.obj.model).xyz;
        const float3 patchPos1WS = mul(float4(patchPos1, 1.0f), geo.obj.model).xyz;
        const float3 patchPos2WS = mul(float4(patchPos2, 1.0f), geo.obj.model).xyz;
        float2 dUVdx = 0.0f.xx;
        float2 dUVdy = 0.0f.xx;
        const bool useUvDerivatives = ReyesEstimateUvDerivativesFromPatch(
            reyesCamera,
            patchPos0WS,
            patchPos1WS,
            patchPos2WS,
            patchUv0,
            patchUv1,
            patchUv2,
            dUVdx,
            dUVdy);
        ReyesApplyGeometricDisplacement3(
            reyesMaterialInfo,
            patchPos0,
            patchPos1,
            patchPos2,
            patchPos0WS,
            patchPos1WS,
            patchPos2WS,
            patchNormal0,
            patchNormal1,
            patchNormal2,
            patchUv0,
            patchUv1,
            patchUv2,
            reyesCamera,
            patchDepth,
            useUvDerivatives,
            dUVdx,
            dUVdy,
            perFrame.heightFadeStartDistance,
            perFrame.heightFadeEndDistance);
    }
}

// Samples the material at a geometry sample. Terrain replaces the sample's world derivatives with ones from its tangent
// plane. isReyesPatch, useReyesGeometricNormal and reyesObjectNormalMapBlend are the resolve's Reyes settings.
MaterialInputs ClodEvaluateMaterial(
    inout ClodGeometrySample geo,
    ClodResolveMaterialInfo materialInfo,
    uint materialFlags,
    ClodCamera cam,
    bool isReyesPatch,
    bool useReyesGeometricNormal,
    float reyesObjectNormalMapBlend,
#if defined(CLOD_RESOLVE_PATH_HIT)
    bool isTerrain, // A literal at each closest-hit entry, so after inlining the other branch is gone.
#endif
    out float2 materialDebugUv,
    out float materialDebugUvValid,
    out float2 materialDebugUvDerivative)
{
    materialDebugUv = 0.0f.xx;
    materialDebugUvValid = 0.0f;
    materialDebugUvDerivative = 0.0f.xx;

    const MeshletResolveData md = geo.md;
    const uint3 triIdx = geo.triIdx;
    const BarycentricDeriv bary = geo.bary;
    const uint2 pixel = geo.pixel;
    const float2 winSize = geo.winSize;
    const float3 posOS = geo.posOS;
    const float3 dpdxOS = geo.dpdxOS;
    const float3 dpdyOS = geo.dpdyOS;
    const float3 worldPosition = geo.positionWS;
    float3 dpdx = geo.dpdxWS;
    float3 dpdy = geo.dpdyWS;
    const float3 normalOS = geo.normalOS;
    const float3 vertexColor = geo.vertexColor;
    const float3x3 normalMatrix = geo.normalMatrix;
    const float3 interpolatedWorldNormal = geo.interpolatedNormalWS;
    const float3 worldNormal = geo.normalWS;
    const float4 tangentWS = geo.tangentWS;

    MaterialInputs materialInputs;
#if defined(CLOD_RESOLVE_PATH_HIT)
    if (isTerrain)
    {
#endif
#if defined(PSO_TERRAIN) || defined(CLOD_RESOLVE_PATH_HIT)
    if (!isReyesPatch)
    {
        float3 terrainDpdxWS;
        float3 terrainDpdyWS;
#if !defined(CLOD_RESOLVE_RAY_HIT) // This reprojects the camera ray through the pixel, which isn't this ray.
        if (CLodResolveEstimateTerrainTangentPlaneDerivatives(cam, pixel, winSize, worldPosition, worldNormal, terrainDpdxWS, terrainDpdyWS))
        {
            dpdx = terrainDpdxWS;
            dpdy = terrainDpdyWS;
        }
#endif
    }

    materialInputs = (MaterialInputs)0;
    InitializeMaterialSelectedMipDebug(materialInputs);
    ApplyTerrainMaterial(materialInfo, worldPosition, dpdx, dpdy, worldNormal, vertexColor, materialInputs);
    if (useReyesGeometricNormal && (materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u)
    {
        const float reyesTerrainNormalBlend = saturate(asfloat(VISBUF_REYES_TERRAIN_NORMAL_BLEND_AS_UINT));
        if (reyesTerrainNormalBlend > 1.0e-4f)
        {
            float3 lowFrequencyTerrainNormalTS;
            float3 lowFrequencyTerrainNormalWS;
            TerrainRvtMaterialSample rvtBaseSample = (TerrainRvtMaterialSample)0;
            rvtBaseSample.fallbackReason = materialInputs.terrainRvtFallbackReason;
            rvtBaseSample.requestedMip = materialInputs.terrainRvtRequestedMip;
            rvtBaseSample.local = materialInputs.terrainRvtLocal;
            rvtBaseSample.terrainClipCount = materialInputs.terrainRvtTerrainClipCount;
            if (TerrainRvtTrySampleNormalBiasedFromMaterialSample(
                materialInfo.terrainSetIndex,
                rvtBaseSample,
                interpolatedWorldNormal,
                VISBUF_REYES_TERRAIN_NORMAL_MIP_BIAS,
                lowFrequencyTerrainNormalTS,
                lowFrequencyTerrainNormalWS))
            {
                const float highFrequencyNormalLengthSq = dot(materialInputs.normalWS, materialInputs.normalWS);
                const float3 highFrequencyTerrainNormalWS = highFrequencyNormalLengthSq > 1.0e-8f
                    ? materialInputs.normalWS * rsqrt(highFrequencyNormalLengthSq)
                    : worldNormal;
                materialInputs.normalWS = normalize(lerp(highFrequencyTerrainNormalWS, lowFrequencyTerrainNormalWS, reyesTerrainNormalBlend));
            }
        }
    }
#endif
#if defined(CLOD_RESOLVE_PATH_HIT)
    }
    else
    {
#endif
#if !defined(PSO_TERRAIN) || defined(CLOD_RESOLVE_PATH_HIT)
#if defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    // Object triplanar materials have their own evaluation variant (MaterialCompileObjectTriplanar -> PSO_OBJECT_TRIPLANAR),
    // so each variant compiles one sampling path. Both in one shader made every material pay the triplanar path's registers:
    // 18 samples a texture, 82 sample ops for four textures.
#if defined(PSO_OBJECT_TRIPLANAR)
    const bool isObjectTriplanarMaterial = true;
#else
    const bool isObjectTriplanarMaterial = false;
#endif
#else
    const bool isObjectTriplanarMaterial = (materialFlags & MATERIAL_OBJECT_TRIPLANAR_STOCHASTIC) != 0u;
#endif
    const bool needsObjectSpaceNormalUv =
        (materialFlags & MATERIAL_NORMAL_MAP) != 0u && MaterialUsesObjectSpaceNormalMap(materialFlags);
#if defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
    const bool needsMaterialDebugUv = false;
#else
    const bool needsMaterialDebugUv = true;
#endif
#if MATERIAL_EVAL_COMPILED_UV_REQUIREMENTS
#if defined(PSO_BASE_COLOR_TEXTURE) || defined(PSO_OPACITY_TEXTURE) || defined(PSO_METALLIC_TEXTURE) || \
    defined(PSO_ROUGHNESS_TEXTURE) || defined(PSO_NORMAL_MAP) || defined(PSO_AO_TEXTURE) || \
    defined(PSO_EMISSIVE_TEXTURE) || defined(PSO_PARALLAX) || defined(PSO_OPENPBR_COAT_TEXTURES) || \
    defined(PSO_OPENPBR_FUZZ_TEXTURES)
    const bool hasCompiledMaterialUvConsumer = true;
#else
    const bool hasCompiledMaterialUvConsumer = false;
#endif
    const bool needsMaterialUvData =
        needsMaterialDebugUv ||
        needsObjectSpaceNormalUv ||
        (!isObjectTriplanarMaterial && hasCompiledMaterialUvConsumer);
#else
    const bool needsMaterialUvData = !isObjectTriplanarMaterial || needsObjectSpaceNormalUv || needsMaterialDebugUv;
#endif
    MaterialUvCache uvCache = (MaterialUvCache)0;
    MaterialUvBindings uvBindings;
    if (needsMaterialUvData)
    {
        BuildClodMaterialUvData(materialInfo, materialFlags, md, triIdx, bary, uvCache, uvBindings);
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
#if defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (isObjectTriplanarMaterial)
    {
        SampleObjectTriplanarStochasticMaterial(
            worldNormal,
            normalOS,
            posOS,
            vertexColor,
            dpdxOS,
            dpdyOS,
            normalMatrix,
            materialInfo,
            materialFlags,
            materialInputs);
    }
    else
    {
        SampleMaterialEvalFromUvCache(
            uvCache,
            uvBindings,
            worldNormal,
            worldPosition,
            vertexColor,
            materialInfo,
            materialFlags,
            dpdx,
            dpdy,
            materialInputs);
    }
#else
    if (isObjectTriplanarMaterial)
    {
        SampleObjectTriplanarStochasticMaterial(
            worldNormal,
            normalOS,
            posOS,
            vertexColor,
            dpdxOS,
            dpdyOS,
            normalMatrix,
            materialInfo,
            materialFlags,
            materialInputs);
    }
    else
    {
        SampleMaterialFromUvCacheRuntimeWithVertexTangent(
            uvCache,
            uvBindings,
            worldNormal,
            tangentWS,
            worldPosition,
            vertexColor,
            materialInfo,
            materialFlags,
            dpdx,
            dpdy,
            materialInputs);
    }
    #endif

    if (needsObjectSpaceNormalUv)
    {
#if defined(PSO_NORMAL_MAP)
        const MaterialUvSample objectNormalUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_NORMAL);
        Texture2D<float4> objectNormalTexture = ResourceDescriptorHeap[NonUniformResourceIndex(ResolveMaterialEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_NORMAL, materialInfo.normalTextureIndex, materialInfo.normalStreamingTextureID))];
        SamplerState objectNormalSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.normalSamplerIndex)];
        const float4 objectNormalSample = SampleMaterialTexture2DGrad(
            objectNormalTexture,
            objectNormalSamplerState,
            materialInfo.normalStreamingTextureID,
            objectNormalUv.uv,
            objectNormalUv.dUVdx,
            objectNormalUv.dUVdy,
            materialInputs);
        const float3 objectNormalOS = DecodeMaterialNormalSample(objectNormalSample, materialInfo.normalChannels, materialFlags);
        materialInputs.normalWS = normalize(mul(objectNormalOS, normalMatrix));
#endif
    }

    if (useReyesGeometricNormal)
    {
        const float normalMapLengthSq = dot(materialInputs.normalWS, materialInputs.normalWS);
        const float3 materialNormalWS = normalMapLengthSq > 1.0e-8f
            ? materialInputs.normalWS * rsqrt(normalMapLengthSq)
            : worldNormal;
        materialInputs.normalWS = normalize(lerp(worldNormal, materialNormalWS, reyesObjectNormalMapBlend));
    }
#endif
#if defined(CLOD_RESOLVE_PATH_HIT)
    }
#endif

    // Stage 6 step 3: a coarse cluster's normal spread widens the material's roughness (clodNormalSpread.hlsli).
    CLodApplyNormalSpread(md, triIdx, bary.m_lambda, materialInputs);

    geo.dpdxWS = dpdx;
    geo.dpdyWS = dpdy;
    return materialInputs;
}

// Path hits resolve in pathTracingHit.hlsli: they have no visibility key, and this path reaches wave ops and Reyes.
#if !defined(CLOD_RESOLVE_PATH_HIT)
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
#if defined(PSO_CLOD_VOXEL)
    return ResolveClodVoxelCommonSample(geo, sample);
#else

#if defined(PSO_CLOD_REYES_PATCH)
    const bool isReyesPatch = true;
#else
    const bool isReyesPatch = false;
#endif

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
    float3 evalPos0 = geo.tri.p0;
    float3 evalPos1 = geo.tri.p1;
    float3 evalPos2 = geo.tri.p2;

    if (isReyesPatch)
    {
        float3 patchPos0;
        float3 patchPos1;
        float3 patchPos2;
        ClodFetchReyesPatchPositions(geo, patchPos0, patchPos1, patchPos2);
        CLodResolveDisplaceReyesPatch(
            geo,
            cam,
            perFrame,
            materialInfo,
            reyesMaterialInfo,
            patchPos0,
            patchPos1,
            patchPos2);

        evalPos0 = patchPos0;
        evalPos1 = patchPos1;
        evalPos2 = patchPos2;

        if (materialInfo.geometricDisplacementEnabled != 0u)
        {
            materialFlags &= ~MATERIAL_PARALLAX;
            materialInfo.materialFlags = materialFlags;
        }
    }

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
    float2 materialDebugUv;
    float materialDebugUvValid;
    float2 materialDebugUvDerivative;
#if defined(MATERIAL_EVAL_RESOLVED_TEXTURE_TABLE)
    g_materialEvalResolvedTextureRow = materialDataIndex; // ResolveMaterialEvalTextureDescriptor
#endif
    MaterialInputs materialInputs = ClodEvaluateMaterial(
        geo,
        materialInfo,
        materialFlags,
        cam,
        isReyesPatch,
        useReyesGeometricNormal,
        reyesObjectNormalMapBlend,
        materialDebugUv,
        materialDebugUvValid,
        materialDebugUvDerivative);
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
    materialInputs.sourceObjectId = ClodFetchStableSceneId(geo);
    // Read after the sampling rather than through materialInfo, which would load them before it.
    materialInputs.sourceMaterialId = materialDataBuffer[materialDataIndex].sourceMaterialId;
    materialInputs.materialTableIndex = materialDataIndex;
    materialInputs.semanticFamily = materialDataBuffer[materialDataIndex].semanticFamily;
    materialInputs.surfaceFlags = materialDataBuffer[materialDataIndex].surfaceFlags;
    materialInputs.diagnosticReason = materialDataBuffer[materialDataIndex].diagnosticReason;
    sample.materialFlags = materialFlags;
    sample.materialInputs = materialInputs;
#if defined(VISUTIL_DOUBLE_SIDED_GBUFFER_RESOLVE)
    if (geo.derivativesBackFacing)
    {
        sample.normalWSBase = -sample.normalWSBase;
#if !defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
        sample.normalOS = -sample.normalOS;
#endif
        sample.materialInputs.normalWS = -sample.materialInputs.normalWS;
    }
#endif
#undef CLOD_RESOLVE_LATE_MATERIAL_LOAD
    return true;
#endif // PSO_CLOD_VOXEL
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
    sample.materialInputs = resolvedSample.materialInputs;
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
    sample.materialInputs = resolvedSample.materialInputs;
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
    sample.materialInputs = resolvedSample.materialInputs;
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
    sample.materialInputs = resolvedSample.materialInputs;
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
    sample.materialInputs = resolvedSample.materialInputs;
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
