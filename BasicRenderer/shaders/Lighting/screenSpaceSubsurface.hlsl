// The screen-space subsurface pass (OP10.8; ScreenSpaceSubsurfacePass.h; Materials_Overhaul_Plan.md §11.7): subsurface without
// hardware ray tracing, after deferred or stochastic lighting. Deferred lighting shaded each SUBSURFACE pixel's local fallback and
// wrote its diffuse light per unit albedo E and its profile (deferred.hlsl DeferredScreenSpaceSubsurface). This replaces the
// fallback's multiple scattering, w E_ms E(x), by w E_ms times E spread over the profile:
//   - the profile is OP10.7's multiple-scattering Burley profile (slabSubsurfaceHybrid.hlsli: d per channel), its single scattering
//     left local in lighting;
//   - the spread is Golubev's screen-space Burley diffusion (2018, "Efficient Screen-Space Subsurface Scattering Using Burley's
//     Normalized Diffusion in Real-Time"; 2019 in Unity HDRP): taps on a disc facing the view at the pixel's depth, each radius
//     importance-sampled by the profile's inverse CDF (the channels' mixture of two exponentials), depth-aware (a tap's distance is
//     sqrt(r^2 + dz^2), so other surfaces weigh nothing), normalized per channel by the weights that landed on subsurface pixels;
//   - the tap count is Xie, Zhang, Bhat and others' variance-guided adaptive sampling (2020, "Real-time Subsurface Scattering with
//     Single Pass Variance-guided Adaptive Importance Sampling", as Unreal ships it): 4 to 64 taps per pixel from the per-tap
//     variance of the diffusion that the temporal moments hold (a disoccluded pixel takes 64). The floor is 4, not the plan's 8:
//     with the temporal accumulation 4 matched 8 on every check, at 1.55 ms against 2.41 on the full-screen card (OP10.8);
//   - temporal accumulation of the diffusion over up to SS_SUBSURFACE_HISTORY_MAX frames, reprojected by the motion vectors and kept
//     where last frame's pixel was the same depth.
// The result adds w E_ms (accumulated diffusion - E(x)) to the HDR target: the local term lighting kept is replaced by the spread one.
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "PerPassRootConstants/screenSpaceSubsurfaceRootConstants.h"
#include "MaterialsShaders/include/surfaceHeader.hlsli"
// The profile's functions (slabSubsurfaceHybrid.hlsli) come with the SUBSURFACE kind, whose interface needs the closure API; the pass
// reads no closure tables and declares none.
#ifndef SLAB_TABLE_GGX
#define SLAB_TABLE_GGX(i) (0.0f).xx
#define SLAB_TABLE_FON(i) (0.0f)
#define SLAB_TABLE_AVERAGE(i) (0.0f).xx
#define SLAB_TABLE_FUZZ(i) (0.0f).xxxx
#endif
#include "MaterialsShaders/include/slabSurface.hlsli"
#include "MaterialsShaders/include/slabSubsurfaceHybrid.hlsli"
#include "include/screenSpaceSubsurface.hlsli"

#define SS_SUBSURFACE_HISTORY_MAX 16.0f
#define SS_SUBSURFACE_MIN_TAPS 4u
#define SS_SUBSURFACE_MAX_TAPS 64u
// Xie et al.'s target: the taps that bring one frame's relative standard error to this.
#define SS_SUBSURFACE_TARGET_ERROR 0.1f

uint SsSubsurfaceHash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float SsSubsurfaceRandom(inout uint state)
{
    state = SsSubsurfaceHash(state + 0x9e3779b9u);
    return float(state >> 8) * (1.0f / 16777216.0f);
}

// The pixel a thread takes: the deferred classification's subsurface pixel list (every SUBSURFACE pixel, any class), 64 to a group,
// or the grid when SS_SUBSURFACE_LIST_BASE is ~0u.
bool SsSubsurfaceThreadPixel(uint3 groupId, uint3 groupThreadId, uint3 dispatchThreadId, out uint2 pixel)
{
    if (SS_SUBSURFACE_LIST_BASE == 0xFFFFFFFFu) {
        pixel = dispatchThreadId.xy;
        return true;
    }
    StructuredBuffer<uint> pixels = ResourceDescriptorHeap[SS_SUBSURFACE_LIST_SRV];
    const uint packed = pixels[SS_SUBSURFACE_LIST_BASE + groupId.x * 64u + groupThreadId.y * 8u + groupThreadId.x];
    pixel = uint2(packed & 0xFFFFu, packed >> 16u);
    return packed != 0xFFFFFFFFu;
}

[numthreads(8, 8, 1)]
void SsSubsurfaceCS(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    uint2 pixel;
    if (!SsSubsurfaceThreadPixel(groupId, groupThreadId, dispatchThreadId, pixel)) {
        return;
    }
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const int2 size = int2(perFrame.screenResX, perFrame.screenResY);
    if (any(int2(pixel) >= size)) {
        return;
    }
    Texture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    if ((headers[pixel] & MATERIALS_HEADER_SUBSURFACE) == 0u) {
        return;
    }
    RWTexture2D<float4> irradiance = ResourceDescriptorHeap[SS_SUBSURFACE_IRRADIANCE_UAV];
    RWTexture2D<uint4> parameters = ResourceDescriptorHeap[SS_SUBSURFACE_PARAMETERS_UAV];
    const bool odd = (perFrame.frameIndex & 1u) != 0u;
    RWTexture2D<float4> history = ResourceDescriptorHeap[odd ? SS_SUBSURFACE_HISTORY1_UAV : SS_SUBSURFACE_HISTORY0_UAV];
    RWTexture2D<float4> moments = ResourceDescriptorHeap[odd ? SS_SUBSURFACE_MOMENTS1_UAV : SS_SUBSURFACE_MOMENTS0_UAV];
    const float4 e0 = irradiance[pixel];
    if (e0.a <= 0.0f) {
        history[pixel] = 0.0f.xxxx;
        moments[pixel] = 0.0f.xxxx;
        return;
    }
    const ScreenSpaceSubsurfaceProfile profile = ScreenSpaceSubsurfaceUnpack(parameters[pixel]);
    Texture2D<float> depths = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    const float z0 = depths[pixel];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    const Camera camera = cameras[perFrame.mainCameraIndex];
    // Pixels per world unit across the view at depth z0 (the renderer's projection: ndc = view xy / (z projectionInverse)).
    const float2 perUnit = 0.5f * float2(size) / (max(z0, 1.0e-6f) * float2(camera.projectionInverse[0][0], camera.projectionInverse[1][1]));

    // Last frame's pixel and its moments: the variance that sizes this frame's taps, and the history.
    Texture2D<float2> motion = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Motion)];
    const float2 at = float2(pixel) + 0.5f - motion[pixel] * float2(0.5f, -0.5f) * float2(size);
    const int2 back = int2(floor(at));
    float4 held = 0.0f.xxxx;
    float4 heldMoments = 0.0f.xxxx;
    bool same = false;
    if (all(back >= 0) && all(back < size)) {
        RWTexture2D<float4> previousHistory = ResourceDescriptorHeap[odd ? SS_SUBSURFACE_HISTORY0_UAV : SS_SUBSURFACE_HISTORY1_UAV];
        RWTexture2D<float4> previousMoments = ResourceDescriptorHeap[odd ? SS_SUBSURFACE_MOMENTS0_UAV : SS_SUBSURFACE_MOMENTS1_UAV];
        held = previousHistory[uint2(back)];
        heldMoments = previousMoments[uint2(back)];
        same = held.a >= 1.0f && all(isfinite(held)) && heldMoments.z > 0.0f && abs(heldMoments.z - z0) <= 0.02f * z0;
    }
    uint taps = SS_SUBSURFACE_SAMPLES;
    if (taps == 0u) {
        // Xie et al. 2020: the per-tap relative variance (one frame's variance times its taps, over the mean squared) over the target
        // error squared. Without a history, or past the light, the most.
        taps = SS_SUBSURFACE_MAX_TAPS;
        if (same && held.a >= 4.0f) {
            const float mean = heldMoments.x;
            const float variance = max(heldMoments.y - mean * mean, 0.0f);
            const float perTap = variance * max(heldMoments.w, 1.0f) / max(mean * mean, 1.0e-12f);
            taps = mean > 1.0e-6f ? (uint)clamp(ceil(perTap / (SS_SUBSURFACE_TARGET_ERROR * SS_SUBSURFACE_TARGET_ERROR)), (float)SS_SUBSURFACE_MIN_TAPS,
                (float)SS_SUBSURFACE_MAX_TAPS) : SS_SUBSURFACE_MIN_TAPS;
        }
    }

    // The taps: a channel by its share of the energy, a radius from its profile (the mixture of two exponentials), an angle on the
    // golden spiral turned per pixel and frame.
    const float3 q = SlabSubsurfaceChannelProbabilities(profile.energy);
    uint state = SsSubsurfaceHash(pixel.x * 0x8da6b343u ^ pixel.y * 0xd8163841u ^ perFrame.frameIndex * 0xcb1ab31fu);
    const float turn = SsSubsurfaceRandom(state);
    const float stratum = SsSubsurfaceRandom(state);
    float3 sum = 0.0f.xxx;
    float3 weights = 0.0f.xxx;
    [loop]
    for (uint i = 0u; i < taps; ++i) {
        const float pick = SsSubsurfaceRandom(state);
        const float d = pick < q.x ? profile.d.x : (pick < q.x + q.y ? profile.d.y : profile.d.z);
        const float r = SlabSubsurfaceSampleRadius(d, float2(SsSubsurfaceRandom(state), frac((float(i) + stratum) / float(taps))));
        const float phi = 6.28318530718f * frac(float(i) * 0.61803398875f + turn);
        const float2 offset = float2(cos(phi), -sin(phi)) * r * perUnit;
        const int2 tap = int2(floor(float2(pixel) + 0.5f + offset));
        if (any(tap < 0) || any(tap >= size) || (headers[uint2(tap)] & MATERIALS_HEADER_SUBSURFACE) == 0u) {
            continue;
        }
        const float4 e = irradiance[uint2(tap)];
        if (e.a <= 0.0f) {
            continue;
        }
        const float dz = depths[uint2(tap)] - z0;
        const float density = dot(q, SlabSubsurfaceBurleyArea(r, profile.d));
        const float3 w = SlabSubsurfaceBurleyArea(sqrt(r * r + dz * dz), profile.d) / max(density, 1.0e-30f);
        sum += w * e.rgb;
        weights += w;
    }
    float3 diffusion = float3(weights.x > 0.0f ? sum.x / weights.x : e0.r, weights.y > 0.0f ? sum.y / weights.y : e0.g,
        weights.z > 0.0f ? sum.z / weights.z : e0.b);
    if (any(!isfinite(diffusion))) {
        diffusion = e0.rgb;
    }

    // Temporal accumulation and the moments.
    const float lum = dot(diffusion, float3(0.2126f, 0.7152f, 0.0722f));
    float count = 1.0f;
    float3 accumulated = diffusion;
    float2 m = float2(lum, lum * lum);
    if ((SS_SUBSURFACE_FLAGS & SS_SUBSURFACE_FLAG_ACCUMULATE) != 0u && same) {
        count = min(held.a + 1.0f, SS_SUBSURFACE_HISTORY_MAX);
        accumulated = lerp(held.rgb, diffusion, 1.0f / count);
        m = lerp(heldMoments.xy, m, 1.0f / count);
    }
    history[pixel] = float4(accumulated, count);
    moments[pixel] = float4(m, z0, float(taps));

    RWTexture2D<float4> hdr = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Color::HDRColorTarget)];
    const float4 lit = hdr[pixel];
    if ((SS_SUBSURFACE_FLAGS & SS_SUBSURFACE_FLAG_DEBUG) != 0u) {
        hdr[pixel] = float4(float(taps) / float(SS_SUBSURFACE_MAX_TAPS), count / SS_SUBSURFACE_HISTORY_MAX, 0.0f, lit.a);
        return;
    }
    hdr[pixel] = float4(max(lit.rgb + profile.energy * (accumulated - e0.rgb), 0.0f.xxx), lit.a);
}
