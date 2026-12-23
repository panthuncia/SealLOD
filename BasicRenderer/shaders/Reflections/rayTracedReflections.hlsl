// Reflections, first stage: trace one mirror ray per pixel and record what it hit. Hits on a material live on a program are
// classified and evaluated into the hit surface (stage 7), and rayTracedReflectionProgramShade.hlsl lights them from it; a hit
// on no live program gets the environment. Every pixel gets radiance here, because the composite
// uses this texture in place of the environment: pixels that don't trace or don't hit get the environment itself.
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/instanceDrawRecordHelpers.hlsli"
#include "include/materialFlags.hlsli"
#include "include/clodStructs.hlsli"
#include "include/clodPageAccess.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/visibilityPacking.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRayTracingSetupRootConstants.h"
#include "include/clodRayTracingHits.hlsli"
#include "include/reflections/rayTracedReflectionHit.hlsli"
#include "MaterialsShaders/include/surfaceHeader.hlsli"

// The material slot of a hit's cluster, its palette resolved as the resolve does (LoadMeshletResolveData).
uint CLodRtReflectionHitMaterialSlot(uint4 packedCluster, uint drawRecord, uint transformIndex)
{
    const ClodMeshTemplate meshTemplate = ClodLoadMeshTemplateForDraw(drawRecord);
    uint paletteIndex = 0u;
    if (CLodTemplateHasPalette(meshTemplate))
    {
        const uint slab = CLodVisibleClusterPageSlabDescriptorIndex(packedCluster);
        const uint pageOffset = CLodVisibleClusterPageSlabByteOffset(packedCluster);
        const CLodPageHeader header = LoadPageHeader(slab, pageOffset);
        const CLodMeshletDescriptor descriptor = LoadMeshletDescriptor(slab, pageOffset, header.descriptorOffset,
            CLodVisibleClusterLocalMeshletIndex(packedCluster));
        paletteIndex = CLodPaletteIndexFromDescriptor(meshTemplate, CLodVisibleClusterGroupID(packedCluster), transformIndex,
            descriptor.materialSlot);
    }
    return CLodResolveMaterialSlot(meshTemplate, paletteIndex);
}

[numthreads(8, 8, 1)]
void CLodRtReflectionTraceCS(uint3 id : SV_DispatchThreadID)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (id.x >= perFrame.screenResX || id.y >= perFrame.screenResY) {
        return;
    }
    RWTexture2D<float4> output = ResourceDescriptorHeap[CLOD_RT_SEC_OUTPUT_UAV];
    RWStructuredBuffer<CLodRtReflectionHit> hits = ResourceDescriptorHeap[CLOD_RT_SEC_HITS_UAV];
    const uint hitIndex = id.y * perFrame.screenResX + id.x;
    CLodRtReflectionHit record = (CLodRtReflectionHit)0;
    record.drawRecord = CLOD_RT_REFLECTION_NO_HIT;

    Texture2D<uint64_t> visibility = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    const uint64_t key = visibility[id.xy];
    // A domain pixel (layout 5, P5b.3) is its contributor's to light, and the composite (specularIBL.hlsl) skips it: no trace.
    Texture2D<uint> slabHeaders = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    if (key == 0xFFFFFFFFFFFFFFFFull || MaterialsHeaderIsDomain(slabHeaders[id.xy])) {
        output[id.xy] = 0.0f.xxxx;
        hits[hitIndex] = record;
        return;
    }

    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    const Camera camera = cameras[perFrame.mainCameraIndex];
    Texture2D<float4> normals = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
    const float4 normalRoughness = normals[id.xy];
    const float roughness = normalRoughness.w;
    const float3 normal = normalize(normalRoughness.xyz);

    const RayDesc primary = CLodRtCameraRay(camera, id.xy, float2(perFrame.screenResX, perFrame.screenResY));
    const float3 forward = -camera.viewInverse[2].xyz;
    const float distance = UnpackVisKeyDepth(key) / max(dot(primary.Direction, forward), 1e-3f);
    const float3 position = primary.Origin + primary.Direction * distance;
    const float3 direction = normalize(reflect(primary.Direction, all(isfinite(normal)) ? normal : -primary.Direction));

    float3 radiance = CLodRtSampleEnvironment(direction, roughness);
    const float roughnessCutoff = asfloat(CLOD_RT_SEC_ROUGHNESS_CUTOFF);
    if (all(isfinite(normal)) && roughness < roughnessCutoff) {
        RaytracingAccelerationStructure scene = ResourceDescriptorHeap[CLOD_RT_SEC_TLAS_SRV];
        StructuredBuffer<CLodRtClasInfo> clasInfo = ResourceDescriptorHeap[CLOD_RT_SEC_CLAS_INFO_SRV];
        const float pixelSpread = CLodRtPixelConeSpread(camera, float(perFrame.screenResY));
        RayDesc ray;
        ray.Origin = position + normal * max(0.05f, distance * 2e-3f);
        ray.Direction = direction;
        ray.TMin = 0.0f;
        ray.TMax = asfloat(CLOD_RT_SEC_MAX_DISTANCE);
        const CLodRtHit hit = CLodRtTrace(scene, clasInfo, ray, RAY_FLAG_CULL_BACK_FACING_TRIANGLES, 0xFFu, pixelSpread);
        if (hit.hit) {
            record.drawRecord = hit.drawRecord;
            record.transformIndex = hit.transformIndex;
            record.packedCluster = CLodRtPackHitCluster(perFrame.mainCameraIndex, hit.drawRecord, clasInfo[hit.clasSlot]);
            record.materialRow = ClodHostRasterMaterial(CLodRtReflectionHitMaterialSlot(record.packedCluster, hit.drawRecord, hit.transformIndex));
            record.primitive = hit.primitive;
            record.frontFace = hit.frontFace ? 1u : 0u;
            record.barycentrics = hit.barycentrics;
            record.t = hit.t;
            record.surfaceWeight = hit.surfaceWeight;
            // A mirror on a curved or rough surface spreads rays out, so the hit is seen through a wider footprint.
            record.coneWidth = (distance + hit.t) * pixelSpread + hit.t * roughness * roughness;
            record.origin = ray.Origin;
            record.direction = ray.Direction;
        }
    }
    output[id.xy] = float4(radiance, 1.0f);
    hits[hitIndex] = record;
}

// Without a ray tracing scene: no pixel hit anything, so the hit classification and the shades find nothing to do.
[numthreads(8, 8, 1)]
void CLodRtReflectionClearCS(uint3 id : SV_DispatchThreadID)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (id.x >= perFrame.screenResX || id.y >= perFrame.screenResY) {
        return;
    }
    RWTexture2D<float4> output = ResourceDescriptorHeap[CLOD_RT_SEC_OUTPUT_UAV];
    RWStructuredBuffer<CLodRtReflectionHit> hits = ResourceDescriptorHeap[CLOD_RT_SEC_HITS_UAV];
    CLodRtReflectionHit record = (CLodRtReflectionHit)0;
    record.drawRecord = CLOD_RT_REFLECTION_NO_HIT;
    hits[id.y * perFrame.screenResX + id.x] = record;
    output[id.xy] = 0.0f.xxxx;
}
