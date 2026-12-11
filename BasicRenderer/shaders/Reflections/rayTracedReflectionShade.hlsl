// Reflections, second stage: shade each hit with the same material resolve and light loop as primary surfaces. Hits whose
// material is live on a program are left to rayTracedReflectionProgramShade.hlsl (stage 7). The resolve
// is compiled with CLOD_RESOLVE_RAY_HIT, which takes barycentrics from the ray and gradients from a ray cone instead of
// projecting a pixel. Built twice: without PSO_TERRAIN for everything else, and with it for terrain, each skipping the other.
#define CLOD_RESOLVE_RAY_HIT 1
// The shadow map only has pages for what the camera sees; the sun is shadowed by a ray instead.
#define LIGHTING_NO_VIRTUAL_SHADOW_MAPS 1
// Every hit is lit through the shared slab closure API (docs/material/Slab_Implementation_Plan.md P4.5), its surface
// built from the material (BuildSlabMaterialSurface): RayTracedReflectionsPass declares Materials::Slab::*.
#define LIGHTING_SLAB_SURFACES 1
#define SLAB_LIGHTING_NO_STORAGE 1

static uint4 g_clodRtPackedCluster;
static uint g_clodRtHitTransformIndex = 0xFFFFFFFFu;
static float2 g_clodRtBarycentrics;
static float g_clodRtConeWidth;

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/visUtilCommon.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"
#include "include/clodResolveCommon.hlsli"
#include "include/lighting.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRayTracingSetupRootConstants.h"
#include "include/clodRayTracingScene.hlsli"
#include "include/reflections/rayTracedReflectionHit.hlsli"
#include "include/materials/oldPathCounters.hlsli"

// RAYQUERY_FLAG_ALLOW_CLUSTERED_GEOMETRY. See clodRayTracingHits.hlsli.
#define CLOD_RT_RAYQUERY_FLAGS 2

[numthreads(8, 8, 1)]
void CLodRtReflectionShadeCS(uint3 id : SV_DispatchThreadID)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (id.x >= perFrame.screenResX || id.y >= perFrame.screenResY) {
        return;
    }
    RWStructuredBuffer<CLodRtReflectionHit> hits = ResourceDescriptorHeap[CLOD_RT_SEC_HITS_UAV];
    const CLodRtReflectionHit hit = hits[id.y * perFrame.screenResX + id.x];
    if (hit.drawRecord == CLOD_RT_REFLECTION_NO_HIT) {
        return;
    }
    // A hit on a material live on a program was evaluated into the hit surface: rayTracedReflectionProgramShade.hlsl lights it.
    if (CLodRtReflectionHitBin(hit) != 0xFFFFFFFFu) {
        return;
    }

    StructuredBuffer<PerMeshBuffer> perMeshBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMeshBuffer)];
    const PerMeshBuffer perMesh = perMeshBuffer[LoadMeshTemplateForDraw(hit.drawRecord).materialSlotBase];
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const uint materialFlags = materials[perMesh.materialDataIndex].materialFlags;
#if defined(PSO_TERRAIN)
    if ((materialFlags & (MATERIAL_TERRAIN)) == 0u) {
        return;
    }
#else
    if ((materialFlags & (MATERIAL_TERRAIN)) != 0u) {
        return;
    }
#endif
#if defined(PSO_TERRAIN)
    BrCountOldPath(BR_OLD_PATH_RAY_HIT_TERRAIN);
#else
    BrCountOldPath(BR_OLD_PATH_RAY_HIT);
#endif

    g_clodRtPackedCluster = hit.packedCluster;
    g_clodRtHitTransformIndex = hit.transformIndex;
    g_clodRtBarycentrics = hit.barycentrics;
    g_clodRtConeWidth = hit.coneWidth;

    ClodGBufferColorSample sample;
    const uint64_t key = PackVisKey(hit.t, 0u, hit.primitive);
    if (!ResolveClodGBufferColorSampleFromVisKeyWithFace(key, id.xy, false, sample)) {
        return;
    }

    const float3 position = hit.origin + hit.direction * hit.t;
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    const Camera camera = cameras[perFrame.mainCameraIndex];

    FragmentInfo fragment = (FragmentInfo)0;
    fragment.pixelCoords = id.xy;
    fragment.fragPosWorldSpace = position;
    fragment.fragPosViewSpace = mul(float4(position, 1.0f), camera.view).xyz;
#if defined(PSO_TERRAIN)
    // Terrain's own surface (terrainMaterial.hlsli), never MaterialInputs (Materials_Cutover.md C5).
    const TerrainSurface terrain = sample.terrain.surface;
    BrTerrainFillFragment(fragment, terrain, -hit.direction, float2(id.xy), SCREEN_SPACE_AO_MODE_OFF, hit.frontFace != 0u, materialFlags);
#else
    FillFragmentInfoDirect(fragment, sample.materialInputs, -hit.direction, float2(id.xy), SCREEN_SPACE_AO_MODE_OFF, false, hit.frontFace != 0u, materialFlags);
#endif

    // This pass sets none of the lighting root switches, so it states its options: every light, and the sun's
    // visibility by ray.
    DirectLightingOptions lightingOptions = MakeDirectLightingOptions(true, SHADOWING_MODE_NONE);
    if (HasSunLight(perFrame)) {
        StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
        const LightInfo sun = lights[perFrame.sunLightIndex];
        if (sun.shadowCaster != 0u) {
            RaytracingAccelerationStructure scene = ResourceDescriptorHeap[CLOD_RT_SEC_TLAS_SRV];
            RayDesc ray;
            ray.Origin = position + fragment.normalWS * max(0.05f, hit.coneWidth);
            ray.Direction = normalize(-sun.dirWorldSpace.xyz);
            ray.TMin = 0.0f;
            ray.TMax = 100000.0f;
            // Alpha-tested casters count as solid here: this is a shadow seen in a reflection, and it keeps this pass simple.
            RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, CLOD_RT_RAYQUERY_FLAGS> query;
            query.TraceRayInline(scene, RAY_FLAG_NONE, 0xFFu, ray);
            query.Proceed();
            lightingOptions.sunOcclusion = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1.0f : 0.0f;
        }
    }

    // The lit surface, emission included: the material's slab closures.
    SlabSurface surface;
#if defined(PSO_TERRAIN)
    // One slab closure, as terrain evaluation stores it (terrainSurfaceTree.hlsli), with the dominant layer's glint.
    BuildSlabLightingSurface(fragment, false, (SlabStoredCover)0, false, (SlabStoredFuzz)0, 0u, 0u.xxxx, surface);
    if (terrain.glintEnabled != 0u) {
        SlabLightingApplyGlint(surface, SlabGlintPrepare(SlabUnpackGlintParameters(terrain.glintParameters), terrain.glintUv, terrain.glintDUVdx,
            terrain.glintDUVdy));
    }
#else
    BuildSlabMaterialSurface(fragment, sample.materialInputs, surface);
#endif
    const float3 lit = lightFragmentSurface(fragment, surface, camera, perFrame.activeEnvironmentIndex, lightingOptions).lighting;
    RWTexture2D<float4> output = ResourceDescriptorHeap[CLOD_RT_SEC_OUTPUT_UAV];
    output[id.xy] = float4(lit, 1.0f);
}
