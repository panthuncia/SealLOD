// The ray traced subsurface pass (OP10.7; Materials_Overhaul_Plan.md §11.7, after Zhang and d'Eon 2025, "Real-Time Subsurface
// Scattering via Hybrid ReSTIR-Path-Tracing and Diffusion"), after deferred or stochastic lighting. Lighting has left the SUBSURFACE
// extension's local fallback out of the diffuse (formSurface.hlsli FormSurfaceFoldSubsurface); this adds what enters the medium,
// from the visibility buffer's surface, with the path tracer's hybrid estimator (slabSubsurfaceHybrid.hlsli):
//   - entry: the closure's diffuse transmission, T w (1 - E(mu_v)) (E its specular albedo, T its area weight and its covers'
//     attenuation toward the view), into a cosine-distributed direction;
//   - orders 0 and 1, traced along that direction (the refraction direction), which ReSTIR picks: one fresh candidate and one from
//     last frame's reservoirs (the reprojected pixel's 3x3 neighbourhood), each traced to its exit at this pixel, the target the
//     boundary term (cos x (the channels' transmittance to the exit + 0.1)), M = 1. The chosen candidate's ray is the walk's first
//     segment, so the reuse costs one ray;
//   - orders 2 and up: the multiple-scattering profile, sampled by radius and projected onto the object by a probe ray;
//   - at each exit, a light sample of its own sampler (pathTracingLights.hlsli: the sun or one local light, a shadow ray) and the
//     environment's irradiance (unshadowed), through the exit's (1 - E(mu)) / (1 - E_avg) / pi.
// One branch per pixel, as the path tracer's: the profile with probability P, else the traced orders. The estimate is written
// divided by its modulation (the entry's T w (1 - E(mu_v)) A), which the resolve accumulates over frames and multiplies back.
// RT_SUBSURFACE_HALF_RATE (the setting rayTracedSubsurfaceHalfRate): half of the pixels trace in a frame, the others in the next.
// This file is the trace (the estimate and the reservoirs); rayTracedSubsurfaceResolve.hlsl accumulates and adds it to the HDR target.
#define LIGHTING_SLAB_SURFACES 1
#define LIGHTING_FORM_SURFACES 1
// The exits' shadows are rays.
#define LIGHTING_NO_VIRTUAL_SHADOW_MAPS 1

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "include/lighting.hlsli"
#include "include/IBL.hlsli"
#include "include/pathTracingLights.hlsli"
#include "include/instanceDrawRecordHelpers.hlsli"
#include "include/materialFlags.hlsli"
#include "include/clodStructs.hlsli"
#include "include/clodPageAccess.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/visibilityPacking.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRayTracingSetupRootConstants.h"
#include "include/clodRayTracingHits.hlsli"
#include "PerPassRootConstants/rayTracedSubsurfaceRootConstants.h"
#include "include/rayTracedSubsurfaceReservoir.hlsli"

#if FORM_SURFACE_SUBSURFACE_ANY
#include "MaterialsShaders/include/slabSubsurfaceHybrid.hlsli"
#endif

#define RT_SUBSURFACE_PI 3.14159265359f
// The target's floor: thick media transmit nothing to any exit, and their directions are then picked by the cosine alone.
#define RT_SUBSURFACE_TARGET_FLOOR 0.1f

#if FORM_SURFACE_SUBSURFACE_ANY
// A triangle hit's geometric normal, world space, unoriented (as the alpha test fetches the triangle: clodRayTracingHits.hlsli).
float3 RtSubsurfaceHitNormal(StructuredBuffer<CLodRtClasInfo> clasInfo, CLodRtHit hit)
{
    CLodRasterClusterSource source = (CLodRasterClusterSource)0;
    source.packedCluster = CLodRtPackHitCluster(0u, hit.drawRecord, clasInfo[hit.clasSlot]);
    source.assemblyTransformIndex = hit.transformIndex;
    source.paletteIndex = CLOD_PALETTE_INDEX_FROM_PAGE;
    CLodRasterCluster cluster;
    if (CLodLoadRasterCluster(source, cluster) != CLOD_RASTER_CLUSTER_OK) {
        return 0.0f.xxx;
    }
    ByteAddressBuffer slab = ResourceDescriptorHeap[NonUniformResourceIndex(cluster.slabDescriptorIndex)];
    const uint triangleAddress = CLodRasterTriangleStreamAddress(cluster) + hit.primitive * 3u;
    const uint word = slab.Load(triangleAddress & ~3u);
    const uint nextWord = slab.Load((triangleAddress & ~3u) + 4u);
    const uint shift = (triangleAddress & 3u) * 8u;
    const uint packedIndices = shift == 0u ? word : ((word >> shift) | (nextWord << (32u - shift)));
    const uint3 indices = uint3(packedIndices & 0xFFu, (packedIndices >> 8u) & 0xFFu, (packedIndices >> 16u) & 0xFFu);
    const row_major matrix model = ClodLoadAssemblyInstanceTransform(ClodHostLoadDrawRecord(hit.drawRecord), hit.transformIndex).model;
    const float3 p0 = mul(float4(CLodRasterLoadPosition(cluster, slab, indices.x), 1.0f), model).xyz;
    const float3 p1 = mul(float4(CLodRasterLoadPosition(cluster, slab, indices.y), 1.0f), model).xyz;
    const float3 p2 = mul(float4(CLodRasterLoadPosition(cluster, slab, indices.z), 1.0f), model).xyz;
    const float3 n = cross(p1 - p0, p2 - p0);
    const float length2 = dot(n, n);
    return length2 > 0.0f ? n * rsqrt(length2) : 0.0f.xxx;
}

// The entry closure's specular, which every exit shares (a homogeneous medium inside one material: the exit's own closure is not
// read).
struct RtSubsurfaceInterface
{
    SlabClosure closure;
    float roughness;
    SlabGgxAlbedo average;
    float3 exitScale; // 1 / (1 - E_avg)
};

float3 RtSubsurfaceComplement(RtSubsurfaceInterface s, float mu)
{
    return 1.0f - SlabSpecularAlbedo(s.closure, SlabLookupGgx(s.roughness, saturate(mu)), s.average);
}

struct RtSubsurfaceScene
{
    RaytracingAccelerationStructure tlas;
    StructuredBuffer<CLodRtClasInfo> clasInfo;
};

// A segment inside the medium: from origin along direction to the surface (no culling: it leaves through a back face). The entry's
// segments skip hits nearer than the inset (tMin), where a coarser BVH level of the entered surface can lie below the raster one.
CLodRtHit RtSubsurfaceTraceInside(RtSubsurfaceScene scene, float3 origin, float3 direction, float tMin, float tMax)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = tMin;
    ray.TMax = tMax;
    return CLodRtTrace(scene.tlas, scene.clasInfo, ray, RAY_FLAG_NONE, 0xFFu, 0.0f);
}

// The light leaving the medium at x (outward the exit's outward normal), per unit of the path's throughput: a light sample and its
// shadow ray, and the environment's irradiance.
float3 RtSubsurfaceExitLight(RtSubsurfaceScene scene, RtSubsurfaceInterface s, float3 x, float3 outward, uint environmentIndex, inout PathRng rng)
{
    const float offset = max(2.0e-3f, max(abs(x.x), max(abs(x.y), abs(x.z))) * 3.0e-7f);
    const float3 origin = x + outward * offset;
    float3 light = irradianceSH(outward, environmentIndex) * (1.0f / RT_SUBSURFACE_PI);
    const PathLightSample sample = PathSampleOneLight(origin, false, rng);
    const float muL = dot(outward, sample.direction);
    if (sample.valid && muL > 0.0f) {
        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = sample.direction;
        ray.TMin = 0.0f;
        ray.TMax = sample.distance;
        const CLodRtHit hit = CLodRtTrace(scene.tlas, scene.clasInfo, ray, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_BACK_FACING_TRIANGLES,
            0xFFu, 0.0f);
        if (!hit.hit) {
            light += RtSubsurfaceComplement(s, muL) * s.exitScale * (muL / RT_SUBSURFACE_PI) * sample.radiance / max(sample.pdf, 1.0e-20f);
        }
    }
    return light;
}

// The boundary term the reservoirs target, for a direction of cosine mu whose segment exits at distance t (0 for none).
float RtSubsurfaceTarget(float mu, bool exits, float t, float3 sigmaT, float3 q)
{
    return exits && mu > 0.0f ? mu * (dot(q, exp(-sigmaT * t)) + RT_SUBSURFACE_TARGET_FLOOR) : 0.0f;
}
#endif

// One pixel's estimate, modulation and reservoir. Without trace (half rate), no rays: the modulation, the surface the resolve compares
// (the reservoir's depth and normal) and an estimate marked as its neighbours' to fill.
void RtSubsurfaceTracePixel(uint2 id, bool trace)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (id.x >= perFrame.screenResX || id.y >= perFrame.screenResY) {
        return;
    }
    RWTexture2D<float4> signal = ResourceDescriptorHeap[RT_SUBSURFACE_SIGNAL_UAV];
    RWTexture2D<float4> modulation = ResourceDescriptorHeap[RT_SUBSURFACE_MODULATION_UAV];
    const bool odd = (perFrame.frameIndex & 1u) != 0u;
    RWStructuredBuffer<uint4> reservoirs = ResourceDescriptorHeap[odd ? RT_SUBSURFACE_RESERVOIR1_UAV : RT_SUBSURFACE_RESERVOIR0_UAV];
    const uint index = id.y * perFrame.screenResX + id.x;

#if FORM_SURFACE_SUBSURFACE_ANY
    // Only the pixels whose header has a SUBSURFACE extension are written (the resolve reads the header too): a frame without
    // subsurface costs a header read per pixel.
    const uint header = FormSurfaceHeader(id.xy);
    if ((header & MATERIALS_HEADER_SUBSURFACE) == 0u) {
        return;
    }
    signal[id.xy] = 0.0f.xxxx;
    modulation[id.xy] = 0.0f.xxxx;
    reservoirs[index] = 0u.xxxx;
    // Without a BVH, or while lighting kept the local fallback in the diffuse (the BVH's first frame), nothing is added.
    if (RT_SUBSURFACE_TRACED == 0u || perFrame.subsurfaceRayTraced == 0u) {
        return;
    }
    Texture2D<uint64_t> visibility = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    const uint64_t key = visibility[id.xy];
    if (key == 0xFFFFFFFFFFFFFFFFull) {
        return;
    }
    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const ClodCamera camera = cameras[perFrame.mainCameraIndex];
    const float2 resolution = float2(perFrame.screenResX, perFrame.screenResY);
    const RayDesc primary = CLodRtCameraRay(camera, id.xy, resolution);
    const float3 forward = -camera.viewInverse[2].xyz;
    const float depth = UnpackVisKeyDepth(key);
    const float distance = depth / max(dot(primary.Direction, forward), 1e-3f);
    float3 position = primary.Origin + primary.Direction * distance;

    FragmentInfo fragment = (FragmentInfo)0;
    fragment.pixelCoords = float2(id.xy);
    fragment.viewWS = -primary.Direction;
    if ((header & MATERIALS_HEADER_SIMPLE) != 0u) {
        // Layout 11 (OP10.8, D149): a simple SUBSURFACE pixel's closure is the guide targets'.
        FormSurfaceSimpleFragment(fragment);
    }
    FormSurface surface;
    SlabSurfaceClosure entryClosure;
    uint entryIndex;
    uint4 words;
    float w;
    if (!FormSurfaceLoad(fragment, header, surface) || !FormSurfaceSubsurfaceOf(surface, header, id.xy, entryClosure, entryIndex, words, w)) {
        return;
    }
    float3 sigmaA, sigmaS;
    float g;
    FormSurfaceDecodeSubsurface(words, sigmaA, sigmaS, g);
    const float3 sigmaT = sigmaA + sigmaS;
    if (!all(sigmaT > 0.0f)) {
        return;
    }
    const float3 shadingNormal = normalize(entryClosure.normal);

    RtSubsurfaceInterface face;
    face.closure = SlabClosureSlabParameters(entryClosure);
    face.roughness = SlabClosureSlabRoughness(entryClosure);
    face.average = SlabLookupGgxAverage(face.roughness);
    face.exitScale = 1.0f / max(1.0f - SlabSpecularAverageOf(face.closure.f0, face.closure.f90, face.average), 1.0e-6f);
    // Lighting took w A out of this closure's albedo, which it lights by the closure's area weight and through its covers, so what
    // enters carries both. The resolve multiplies by the modulation alone, which has them from here.
    const float3 entry = FormSurfaceSubsurfaceTransfer(surface, entryIndex) * w * RtSubsurfaceComplement(face, dot(shadingNormal, fragment.viewWS));
    const float3 albedo = SlabSubsurfaceMultipleScatteringAlbedo(sigmaS / sigmaT, g);
    const float3 modulated = max(entry * albedo, 1.0e-4f.xxx);
    modulation[id.xy] = float4(modulated, 1.0f);
#if RT_SUBSURFACE_HALF_RATE
    if (!trace) {
        RtSubsurfaceReservoir untraced;
        untraced.direction = float3(0.0f, 0.0f, 1.0f);
        untraced.weight = 0.0f;
        untraced.depth = depth;
        untraced.normal = shadingNormal;
        untraced.frame = perFrame.frameIndex;
        reservoirs[index] = RtSubsurfacePackReservoir(untraced);
        signal[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.5f);
        return;
    }
#endif

    RtSubsurfaceScene scene;
    scene.tlas = ResourceDescriptorHeap[CLOD_RT_SEC_TLAS_SRV];
    scene.clasInfo = ResourceDescriptorHeap[CLOD_RT_SEC_CLAS_INFO_SRV];
    PathRng rng = PathRngCreate(id.xy, perFrame.frameIndex, 0x5u);
    // The entry on the BVH's surface: the visibility buffer's depth is the raster cluster's, which a millimetre medium cannot take
    // as its entry (the walk would start below most of its single scattering). A ray along the camera ray across the depth finds
    // the BVH's triangle: its point, its geometric normal (the walk's and the probe's frame, as the path tracer's) and its object.
    // Without that hit the light leaves where it entered (below), at the depth's point and the shading normal.
    float3 n = shadingNormal;
    float inset = max(2.0e-3f, distance * 5.0e-4f);
    CLodRtHit entryHit = (CLodRtHit)0;
    {
        const float guard = max(1.0e-2f, distance * 2.0e-3f);
        RayDesc onto;
        onto.Origin = position - primary.Direction * guard;
        onto.Direction = primary.Direction;
        onto.TMin = 0.0f;
        onto.TMax = 2.0f * guard;
        entryHit = CLodRtTrace(scene.tlas, scene.clasInfo, onto, RAY_FLAG_CULL_BACK_FACING_TRIANGLES, 0xFFu, 0.0f);
        const float3 geometric = entryHit.hit ? RtSubsurfaceHitNormal(scene.clasInfo, entryHit) : 0.0f.xxx;
        if (any(geometric != 0.0f)) {
            position = onto.Origin + onto.Direction * entryHit.t;
            n = dot(geometric, primary.Direction) <= 0.0f ? geometric : -geometric;
            inset = max(1.0e-4f, max(abs(position.x), max(abs(position.y), abs(position.z))) * 3.0e-7f);
        }
        else {
            entryHit.hit = false;
        }
    }
#if RT_SUBSURFACE_HALF_RATE
    // The reservoirs' normal is one an untraced pixel knows too: the triangle's comes with the entry ray.
    const float3 storedNormal = shadingNormal;
#else
    const float3 storedNormal = n;
#endif
    float3 t, b;
    SlabSubsurfaceBasis(n, t, b);
    const float3 inside = position - n * inset;
    const float3 q = SlabSubsurfaceChannelProbabilities(entry * albedo);

    // ---- The refraction direction: a fresh candidate, and last frame's (ReSTIR, M = 1).
    const float2 u = PathRngNext2(rng);
    const float radius = sqrt(u.x);
    float3 chosen = float3(radius * cos(6.28318530718f * u.y), radius * sin(6.28318530718f * u.y), sqrt(max(1.0f - u.x, 0.0f)));
    CLodRtHit chosenExit = RtSubsurfaceTraceInside(scene, inside, -(t * chosen.x + b * chosen.y + n * chosen.z), inset, 1.0e20f);
    float chosenTarget = RtSubsurfaceTarget(chosen.z, chosenExit.hit, chosenExit.t, sigmaT, q);
    float weightSum = chosen.z > 0.0f ? chosenTarget / (chosen.z / RT_SUBSURFACE_PI) : 0.0f;
    float candidates = 1.0f;
    RWStructuredBuffer<uint4> previous = ResourceDescriptorHeap[odd ? RT_SUBSURFACE_RESERVOIR0_UAV : RT_SUBSURFACE_RESERVOIR1_UAV];
    const float2 pick = PathRngNext2(rng);
    const int2 neighbour = RtSubsurfacePreviousPixel(id.xy, resolution) + int2(min(int(pick.x * 3.0f), 2) - 1, min(int(pick.y * 3.0f), 2) - 1);
    if (all(neighbour >= 0) && all(neighbour < int2(resolution))) {
        const RtSubsurfaceReservoir r = RtSubsurfaceUnpackReservoir(previous[uint(neighbour.y) * perFrame.screenResX + uint(neighbour.x)]);
        if (RtSubsurfaceSimilar(r, depth, storedNormal, perFrame.frameIndex) && r.weight > 0.0f && isfinite(r.weight) && r.direction.z > 0.0f) {
            const CLodRtHit exit = RtSubsurfaceTraceInside(scene, inside, -(t * r.direction.x + b * r.direction.y + n * r.direction.z), inset, 1.0e20f);
            const float target = RtSubsurfaceTarget(r.direction.z, exit.hit, exit.t, sigmaT, q);
            const float reused = target * r.weight;
            candidates += 1.0f;
            weightSum += reused;
            if (weightSum > 0.0f && PathRngNext1(rng) * weightSum < reused) {
                chosen = r.direction;
                chosenExit = exit;
                chosenTarget = target;
            }
        }
    }
    const float W = chosenTarget > 0.0f ? weightSum / (candidates * chosenTarget) : 0.0f;
    RtSubsurfaceReservoir stored;
    stored.direction = chosen;
    stored.weight = W;
    stored.depth = depth;
    stored.normal = storedNormal;
    stored.frame = perFrame.frameIndex;
    reservoirs[index] = RtSubsurfacePackReservoir(stored);

    // ---- The estimate: one branch, the profile's (probability P) or the traced orders'.
    const uint environmentIndex = perFrame.activeEnvironmentIndex;
    const SlabSubsurfaceProfile profile = SlabSubsurfaceMultipleProfile(sigmaS, sigmaT, g);
    const float multipleP = SlabSubsurfaceMultipleBranchProbability(entry, profile, albedo);
    float3 radiance = 0.0f.xxx;
    if (!entryHit.hit) {
        // The surface is not in the BVH (skinned or displaced geometry, CLodDrawIsRayTracingCovered): no ray can follow the light
        // inside, and lighting has already taken the subsurface share out of the diffuse. It leaves where it entered.
        radiance = modulated * RtSubsurfaceExitLight(scene, face, position, n, environmentIndex, rng);
    }
    else if (PathRngNext1(rng) < multipleP) {
        // Orders 2 and up: a radius from the channel picked by the entry's weight times the energy, projected along one of the
        // entry frame's axes onto the object (the probe; its hit on the entered object is the exit).
        const float3 qm = SlabSubsurfaceChannelProbabilities(entry * profile.energy);
        const float pickChannel = PathRngNext1(rng);
        const float d = pickChannel < qm.x ? profile.d.x : (pickChannel < qm.x + qm.y ? profile.d.y : profile.d.z);
        const float r = SlabSubsurfaceSampleRadius(d, PathRngNext2(rng));
        const float2 axisAndAngle = PathRngNext2(rng);
        const float phi = 6.28318530718f * axisAndAngle.y;
        float3 axis = n, across0 = t, across1 = b;
        if (axisAndAngle.x >= SLAB_SUBSURFACE_PROBE_AXIS_N) {
            const bool tangent = axisAndAngle.x < 0.5f * (1.0f + SLAB_SUBSURFACE_PROBE_AXIS_N);
            axis = tangent ? t : b;
            across0 = tangent ? b : n;
            across1 = tangent ? n : t;
        }
        const float height = r + 1.0e-3f;
        RayDesc probe;
        probe.Origin = position + (across0 * cos(phi) + across1 * sin(phi)) * r + axis * height;
        probe.Direction = -axis;
        probe.TMin = 0.0f;
        probe.TMax = 2.0f * height;
        const CLodRtHit hit = CLodRtTrace(scene.tlas, scene.clasInfo, probe, RAY_FLAG_CULL_BACK_FACING_TRIANGLES, 0xFFu, 0.0f);
        const bool sameObject = hit.drawRecord == entryHit.drawRecord && hit.transformIndex == entryHit.transformIndex;
        if (hit.hit && sameObject) {
            const float3 x = probe.Origin + probe.Direction * hit.t;
            const float3 nx = RtSubsurfaceHitNormal(scene.clasInfo, hit);
            if (any(nx != 0.0f)) {
                const float3 outward = dot(nx, probe.Direction) <= 0.0f ? nx : -nx;
                radiance = entry * SlabSubsurfaceProbeWeight(x - position, outward, n, t, b, profile, qm) / multipleP
                    * RtSubsurfaceExitLight(scene, face, x, outward, environmentIndex, rng);
            }
        }
    }
    else if (chosenExit.hit && W > 0.0f) {
        // Orders 0 and 1 along the chosen direction (the walk's first segment, already traced to its exit), its weight f W with f
        // the cosine's density: one free flight past the exit (order 0) or a scattering, a Henyey-Greenstein direction and its
        // segment to the exit (order 1). A second scattering ends the branch (orders 2 and up are the profile's).
        const float3 direction = -(t * chosen.x + b * chosen.y + n * chosen.z);
        float3 throughput = entry * (chosen.z / RT_SUBSURFACE_PI) * W / (1.0f - multipleP);
        float3 p = SlabSubsurfaceChannelProbabilities(throughput);
        const float flight = SlabSubsurfaceFlight(sigmaT, p, PathRngNext2(rng));
        bool exits = false;
        float3 x = 0.0f.xxx;
        float3 exitDirection = direction;
        CLodRtHit exit = chosenExit;
        if (flight >= chosenExit.t) {
            const float3 transmittance = exp(-sigmaT * chosenExit.t);
            throughput *= transmittance / max(dot(p, transmittance), 1.0e-30f);
            x = inside + direction * chosenExit.t;
            exits = true;
        }
        else {
            const float3 transmittance = exp(-sigmaT * flight);
            throughput *= sigmaS * transmittance / max(dot(p, sigmaT * transmittance), 1.0e-30f);
            const float3 scattering = inside + direction * flight;
            exitDirection = SlabSubsurfaceSampleHg(direction, g, PathRngNext2(rng));
            p = SlabSubsurfaceChannelProbabilities(throughput);
            const float second = SlabSubsurfaceFlight(sigmaT, p, PathRngNext2(rng));
            exit = RtSubsurfaceTraceInside(scene, scattering, exitDirection, 0.0f, second);
            if (exit.hit) {
                const float3 exitTransmittance = exp(-sigmaT * exit.t);
                throughput *= exitTransmittance / max(dot(p, exitTransmittance), 1.0e-30f);
                x = scattering + exitDirection * exit.t;
                exits = true;
            }
        }
        if (exits) {
            const float3 nx = RtSubsurfaceHitNormal(scene.clasInfo, exit);
            if (any(nx != 0.0f)) {
                const float3 outward = dot(nx, exitDirection) >= 0.0f ? nx : -nx;
                radiance = throughput * RtSubsurfaceExitLight(scene, face, x, outward, environmentIndex, rng);
            }
        }
    }
    if (any(isnan(radiance)) || any(isinf(radiance))) {
        radiance = 0.0f.xxx;
    }
    signal[id.xy] = float4(radiance / modulated, 1.0f);
#endif
}

#if RT_SUBSURFACE_HALF_RATE
// A group takes the 64 pixels the full-rate one does, a thread two of them, next to each other in the grid and nearly always in the
// list: it traces the one on this frame's half of the checkerboard, or, where both or neither are, alternates between them.
[numthreads(4, 8, 1)]
void RtSubsurfaceTraceCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const uint2 size = uint2(perFrame.screenResX, perFrame.screenResY);
    const uint3 slot = uint3(groupThreadId.x * 2u, groupThreadId.y, 0u);
    const uint3 cell = uint3(groupId.xy * 8u, 0u) + slot;
    uint2 first, second;
    bool firstValid = RtSubsurfaceThreadPixel(groupId, slot, cell, first);
    bool secondValid = RtSubsurfaceThreadPixel(groupId, slot + uint3(1u, 0u, 0u), cell + uint3(1u, 0u, 0u), second);
#if FORM_SURFACE_SUBSURFACE_ANY
    firstValid = firstValid && all(first < size) && (FormSurfaceHeader(min(first, size - 1u)) & MATERIALS_HEADER_SUBSURFACE) != 0u;
    secondValid = secondValid && all(second < size) && (FormSurfaceHeader(min(second, size - 1u)) & MATERIALS_HEADER_SUBSURFACE) != 0u;
#else
    firstValid = false;
    secondValid = false;
#endif
    if (!firstValid && !secondValid) {
        return;
    }
    const uint firstSide = (first.x ^ first.y ^ perFrame.frameIndex) & 1u;
    const uint secondSide = (second.x ^ second.y ^ perFrame.frameIndex) & 1u;
    bool traceSecond = firstSide != secondSide ? secondSide == 0u : ((perFrame.frameIndex ^ groupThreadId.y) & 1u) != 0u;
    // Alone, a pixel traces every frame.
    traceSecond = !firstValid || (secondValid && traceSecond);
    RtSubsurfaceTracePixel(traceSecond ? second : first, true);
    if (firstValid && secondValid) {
        RtSubsurfaceTracePixel(traceSecond ? first : second, false);
    }
}
#else
[numthreads(8, 8, 1)]
void RtSubsurfaceTraceCS(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    uint2 pixel;
    if (RtSubsurfaceThreadPixel(groupId, groupThreadId, dispatchThreadId, pixel)) {
        RtSubsurfaceTracePixel(pixel, true);
    }
}
#endif
