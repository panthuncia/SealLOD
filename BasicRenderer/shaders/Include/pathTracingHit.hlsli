#ifndef PATH_TRACING_HIT_HLSLI
#define PATH_TRACING_HIT_HLSLI

// The CLod material resolve as DXR hit shaders use it: no wave ops, no derivatives, and streaming requests from primary hits
// only. Include this before anything that pulls in utilities.hlsli, since these defines shape what it compiles.
#if defined(__UTILITY_HLSL__)
#error pathTracingHit.hlsli must be included before utilities.hlsli
#endif
#if defined(PSO_TERRAIN) || defined(PSO_CLOD_SKINNING) || defined(PSO_CLOD_VOXEL) || defined(PSO_CLOD_REYES_PATCH)
#error Path hits pick terrain per closest-hit entry and only trace static triangles
#endif

#define CLOD_RESOLVE_PATH_HIT 1
// Diagnostic cost breakdowns, set only through a live PSO recompile: 1 constant material, 2 no shadow rays, 3 no alpha tests,
// 4 primary rays only, 5 no alpha tests on hierarchy roots' instances. 0 is the real path tracer.
#ifndef PATH_TRACE_EXPERIMENT
#define PATH_TRACE_EXPERIMENT 0
#endif
#define CLOD_RESOLVE_RAY_HIT 1
#define VISUTIL_COLOR_ONLY_GBUFFER_EVAL 1
#define PSO_NORMAL_MAP 1
#define PSO_OPENPBR_COAT_COLOR_TEXTURE 1
#define PSO_OPENPBR_COAT_WEIGHT_TEXTURE 1
#define PSO_OPENPBR_COAT_ROUGHNESS_TEXTURE 1
#define PSO_OPENPBR_FUZZ_COLOR_TEXTURE 1
#define PSO_OPENPBR_FUZZ_WEIGHT_TEXTURE 1
#define PSO_OPENPBR_FUZZ_ROUGHNESS_TEXTURE 1

static uint4 g_clodRtPackedCluster;
// The hit's assembly transform (a part portal occurrence), from its TLAS row; sentinel for a root's own clusters.
static uint g_clodRtHitTransformIndex = 0xFFFFFFFFu;
// Why CLodResolvePathHit last returned false, for the pixel watch: 1 primitive past the meshlet's triangles (count and
// material in g_clodPathHitFailureDetail), 2 terrain kind mismatch (the material there).
static uint g_clodPathHitFailure = 0u;
static uint g_clodPathHitFailureDetail = 0u;
// The material slot CLodResolvePathHit last resolved, for the pixel watch's picked hits.
static uint g_clodPathHitMaterialSlot = 0u;

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/visUtilCommon.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"
#include "include/clodResolveCommon.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRayTracingSetupRootConstants.h"
#include "include/clodRayTracingScene.hlsli"

// The pass's descriptor index for the CLAS info buffer, by default in the same root constant the compute RT passes use.
#ifndef CLOD_PATH_HIT_CLAS_INFO_SRV
#define CLOD_PATH_HIT_CLAS_INFO_SRV CLOD_RT_SEC_CLAS_INFO_SRV
#endif

#include "CLodShaders/include/clodFetchPathHit.hlsli"

struct CLodPathHitSurface
{
    MaterialInputs materialInputs; // A general hit's material.
    TerrainSurface terrain;        // A terrain hit's surface (terrainMaterial.hlsli; never MaterialInputs, Materials_Cutover.md C5).
    uint materialFlags;
    float3 geometricNormalWS; // On the same side as interpolatedNormalWS, not necessarily towards the ray.
    float3 interpolatedNormalWS; // Before normal mapping.
    bool frontFace;
    float2 motionVector; // Primary hits only: NDC, current minus previous. Zero past that.
};

// instanceID and instanceIndex are InstanceID() and InstanceIndex(), and clasSlot is ClusterID(). coneWidth is the footprint's width at this hit, in world units.
// isPrimaryHit decides whether the hit may feed streaming and use parallax. isTerrain must be a literal at each closest-hit
// entry, so the other material path folds away. False if the hit doesn't resolve to geometry of that kind.
bool CLodResolvePathHit(
    uint instanceID,
    uint instanceIndex,
    uint clasSlot,
    uint primitive,
    float2 barycentrics,
    bool frontFace,
    float3 worldPosition,
    float3 rayDirection,
    float coneWidth,
    bool isPrimaryHit,
    bool isTerrain,
    out CLodPathHitSurface hit)
{
    hit = (CLodPathHitSurface)0;
    hit.frontFace = frontFace;
    g_clodPathHitIsPrimary = isPrimaryHit;

    ClodGeometrySample geo;
    if (!ClodFetchPathHitCluster(instanceID, instanceIndex, clasSlot, primitive, frontFace, CLOD_PATH_HIT_CLAS_INFO_SRV, geo))
    {
        g_clodPathHitFailure = 1u;
        g_clodPathHitFailureDetail = ClodClusterTriangleCount(geo) | (ClodHostMaterialDataIndex(geo.materialSlot) << 8u);
        return false;
    }

    g_clodPathHitMaterialSlot = geo.materialSlot;
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const uint hitMaterialDataIndex = ClodHostMaterialDataIndex(geo.materialSlot);
    MaterialInfo materialInfo = materials[hitMaterialDataIndex];
    if (isTerrain != ((materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u))
    {
        g_clodPathHitFailure = 2u;
        g_clodPathHitFailureDetail = hitMaterialDataIndex;
        return false;
    }
    if (!isPrimaryHit)
    {
        materialInfo.materialFlags &= ~MATERIAL_PARALLAX; // It takes its view direction from the main camera.
    }
    const uint materialFlags = materialInfo.materialFlags;

    ClodFetchPathHitSurface(geo, barycentrics, rayDirection, coneWidth, CLodResolveNeedsWorldDerivatives(materialFlags));
    hit.interpolatedNormalWS = geo.normalWS;
    hit.geometricNormalWS = geo.geometricNormalWS;

    if (isPrimaryHit)
    {
        hit.motionVector = ClodFetchPathHitMotionVector(geo);
    }

    geo.positionWS = worldPosition;

#if PATH_TRACE_EXPERIMENT == 1 // Cost breakdown only: a constant material instead of evaluating it.
    hit.materialInputs = (MaterialInputs)0;
    hit.materialInputs.albedo = 0.5f.xxx;
    hit.materialInputs.normalWS = geo.normalWS;
    hit.materialInputs.coatNormalWS = geo.normalWS;
    hit.materialInputs.roughness = 0.8f;
    hit.materialInputs.opacity = 1.0f;
    hit.materialInputs.ambientOcclusion = 1.0f;
    hit.terrain = BrTerrainSurfaceEmpty();
    hit.terrain.albedo = 0.5f.xxx;
    hit.terrain.normalWS = geo.normalWS;
    hit.terrain.roughness = 0.8f;
    hit.terrain.opacity = 1.0f;
    hit.terrain.ambientOcclusion = 1.0f;
#else
    if (isTerrain)
    {
        hit.terrain = ClodEvaluateTerrain(geo, materialInfo, (Camera)0, false, false);
    }
    else
    {
        float2 unusedDebugUv;
        float unusedDebugUvValid;
        float2 unusedDebugUvDerivative;
        hit.materialInputs = ClodEvaluateMaterial(
            geo,
            materialInfo,
            materialFlags,
            false,
            1.0f,
            unusedDebugUv,
            unusedDebugUvValid,
            unusedDebugUvDerivative);
        // The coat keeps the interpolated normal (MaterialInputs::coatNormalWS), unbent by the base's normal map.
        hit.materialInputs.coatNormalWS = normalize(geo.normalWS);
    }
#endif
    hit.materialFlags = materialFlags;
    return true;
}

// What the slab surface builder and the BSDF read, for a surface CLodResolvePathHit produced (isTerrain as it was given). No
// GTAO: it's a screen-space input.
void CLodPathHitFillFragment(CLodPathHitSurface hit, bool isTerrain, float3 worldPosition, float3 rayDirection, uint2 pixel, out FragmentInfo fragment)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];

    fragment = (FragmentInfo)0;
    fragment.pixelCoords = pixel;
    fragment.fragPosWorldSpace = worldPosition;
    fragment.fragPosViewSpace = mul(float4(worldPosition, 1.0f), cameras[perFrame.mainCameraIndex].view).xyz;
    if (isTerrain)
    {
        BrTerrainFillFragment(fragment, hit.terrain, -rayDirection, float2(pixel), SCREEN_SPACE_AO_MODE_OFF, hit.frontFace, hit.materialFlags);
    }
    else
    {
        FillFragmentInfoDirect(fragment, hit.materialInputs, -rayDirection, float2(pixel), SCREEN_SPACE_AO_MODE_OFF, false, hit.frontFace, hit.materialFlags);
    }
}

#endif // PATH_TRACING_HIT_HLSLI
