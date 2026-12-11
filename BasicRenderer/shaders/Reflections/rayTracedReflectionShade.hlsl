// Reflections, second stage, terrain hits: resolve the terrain at the hit and light it with the same light loop as primary
// surfaces. Hits on content rows are classified into their program's bin (or the proxy's) and lit by
// rayTracedReflectionProgramShade.hlsl (stage 7); the fixed shade for them is gone (stage 14c). The resolve is compiled with
// CLOD_RESOLVE_RAY_HIT, which takes barycentrics from the ray and gradients from a ray cone instead of projecting a pixel.
// Compiled with PSO_TERRAIN (RayTracedReflectionsPass.h).
#define CLOD_RESOLVE_RAY_HIT 1
// The shadow map only has pages for what the camera sees; the sun is shadowed by a ray instead.
#define LIGHTING_NO_VIRTUAL_SHADOW_MAPS 1
// The terrain's surface as evaluation stores it (terrainSurfaceTree.hlsli: one slab closure with the dominant layer's glint),
// lit as the deferred passes light a stored tree: a FormSurface (slab/formSurface.hlsli FormSurfaceFromTree). The pass declares
// Materials::Slab::*.
#define LIGHTING_SLAB_SURFACES 1
#define LIGHTING_FORM_SURFACES 1
#define SLAB_LIGHTING_NO_STORAGE 1
#define MATERIALS_FORM_MAX_CLOSURES 1
#if !defined(PSO_TERRAIN)
#error rayTracedReflectionShade.hlsl shades terrain hits only
#endif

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
#include "include/materials/terrainSurfaceTree.hlsli"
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
    // A content hit without a bin (no program or proxy ray hit variant live for its row yet) is not shaded: the output stays
    // cleared there. The 14a counter counts it.
    if ((materialFlags & (MATERIAL_TERRAIN)) == 0u) {
        BrCountOldPath(BR_OLD_PATH_RAY_HIT);
        return;
    }
    BrCountOldPath(BR_OLD_PATH_RAY_HIT_TERRAIN);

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
    // Terrain's own surface (terrainMaterial.hlsli), never MaterialInputs (Materials_Cutover.md C5).
    const TerrainSurface terrain = sample.terrain.surface;
    BrTerrainFillFragment(fragment, terrain, -hit.direction, float2(id.xy), SCREEN_SPACE_AO_MODE_OFF, hit.frontFace != 0u, materialFlags);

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

    // The lit surface, emission included: the terrain's tree on the fragment's shading normal (the two-sided flip and the
    // view-side bend BrTerrainFillFragment applied), its emission folded at the view as a stored pixel's is.
    const MaterialsTree tree = BrTerrainSurfaceTree(terrain, fragment.normalWS);
    FormSurface surface = FormSurfaceFromTree(tree, fragment.viewWS);
    surface.emission = tree.emission + MaterialsTreeEmissionAt(tree, fragment.viewWS);
    const float3 lit = lightFragmentSurface(fragment, surface, camera, perFrame.activeEnvironmentIndex, lightingOptions).lighting;
    RWTexture2D<float4> output = ResourceDescriptorHeap[CLOD_RT_SEC_OUTPUT_UAV];
    output[id.xy] = float4(lit, 1.0f);
}
