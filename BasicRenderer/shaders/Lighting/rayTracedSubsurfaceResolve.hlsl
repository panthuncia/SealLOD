// The ray traced subsurface pass's resolve (OP10.7; RayTracedSubsurfacePass.h): rayTracedSubsurface.hlsl wrote the frame's
// demodulated estimate, its modulation and the reservoirs (whose depth and normal say which pixels are one surface).
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "PerPassRootConstants/rayTracedSubsurfaceRootConstants.h"
#include "include/rayTracedSubsurfaceReservoir.hlsli"
#include "MaterialsShaders/include/surfaceHeader.hlsli"

// Accumulation: at most this many frames in the history's mean.
#define RT_SUBSURFACE_HISTORY_MAX 64.0f
// A sample brighter than this many times both the held history and the pixels around it is scaled down to that.
#define RT_SUBSURFACE_FIREFLY 4.0f

// The trace wrote only the pixels whose header has a SUBSURFACE extension.
bool RtSubsurfacePixel(uint2 pixel)
{
    Texture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    return (headers[pixel] & MATERIALS_HEADER_SUBSURFACE) != 0u;
}

// The resolve: a 5x5 joint-bilateral mean of the demodulated estimate (depth and normal from this frame's reservoirs), blended into
// the reprojected history (up to RT_SUBSURFACE_HISTORY_MAX frames; rejected where last frame's pixel was another surface), then
// multiplied by the modulation and added to the lit HDR target.
[numthreads(8, 8, 1)]
void RtSubsurfaceResolveCS(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    uint2 listed;
    if (!RtSubsurfaceThreadPixel(groupId, groupThreadId, dispatchThreadId, listed)) {
        return;
    }
    const uint3 id = uint3(listed, 0u);
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (id.x >= perFrame.screenResX || id.y >= perFrame.screenResY) {
        return;
    }
    const bool odd = (perFrame.frameIndex & 1u) != 0u;
    RWTexture2D<float4> history = ResourceDescriptorHeap[odd ? RT_SUBSURFACE_HISTORY1_UAV : RT_SUBSURFACE_HISTORY0_UAV];
    RWTexture2D<float4> signal = ResourceDescriptorHeap[RT_SUBSURFACE_SIGNAL_UAV];
    if (!RtSubsurfacePixel(id.xy)) {
        return;
    }
    const float4 centre = signal[id.xy];
    if (centre.a <= 0.0f) {
        history[id.xy] = 0.0f.xxxx;
        return;
    }
    RWTexture2D<float4> modulation = ResourceDescriptorHeap[RT_SUBSURFACE_MODULATION_UAV];
    RWStructuredBuffer<uint4> reservoirs = ResourceDescriptorHeap[odd ? RT_SUBSURFACE_RESERVOIR1_UAV : RT_SUBSURFACE_RESERVOIR0_UAV];
    const RtSubsurfaceReservoir here = RtSubsurfaceUnpackReservoir(reservoirs[id.y * perFrame.screenResX + id.x]);
    const int2 size = int2(perFrame.screenResX, perFrame.screenResY);

    const float3 luminance = float3(0.2126f, 0.7152f, 0.0722f);
    float3 sum = 0.0f.xxx;
    float weights = 0.0f;
    float brightest = 0.0f; // the largest contribution to the sum's luminance, and its weight
    float brightestWeight = 0.0f;
    [unroll]
    for (int y = -2; y <= 2; ++y) {
        [unroll]
        for (int x = -2; x <= 2; ++x) {
            const int2 p = int2(id.xy) + int2(x, y);
            if (any(p < 0) || any(p >= size) || !RtSubsurfacePixel(uint2(p))) {
                continue;
            }
            const float4 s = signal[uint2(p)];
            // Nothing there, or a pixel the half-rate trace left to its neighbours.
            if (s.a < 1.0f) {
                continue;
            }
            const RtSubsurfaceReservoir r = RtSubsurfaceUnpackReservoir(reservoirs[uint(p.y) * perFrame.screenResX + uint(p.x)]);
            const float similarity = exp(-abs(r.depth - here.depth) / max(0.02f * here.depth, 1.0e-4f)) * pow(saturate(dot(r.normal, here.normal)), 8.0f);
            const float weight = (x == 0 && y == 0) ? 1.0f : similarity * 0.5f;
            sum += s.rgb * weight;
            weights += weight;
            const float contribution = dot(s.rgb, luminance) * weight;
            if (contribution > brightest) {
                brightest = contribution;
                brightestWeight = weight;
            }
        }
    }
    // Half rate: no traced pixel of this surface within the mean's reach. The history then stands as it is.
    const bool sampled = weights > 0.0f;
    float3 estimate = sum / max(weights, 1.0e-6f);
    // The mean's luminance without its brightest sample: light that reached the surface is in the other samples too, a firefly is not.
    // The floor keeps the difference's rounding error out where next to nothing else has weight.
    const float aroundLight = max(dot(sum, luminance) - brightest, 0.0f) / max(weights - brightestWeight, 0.05f);
    float count = sampled ? 1.0f : 0.0f;
    RWTexture2D<float4> previousHistory = ResourceDescriptorHeap[odd ? RT_SUBSURFACE_HISTORY0_UAV : RT_SUBSURFACE_HISTORY1_UAV];
    RWStructuredBuffer<uint4> previous = ResourceDescriptorHeap[odd ? RT_SUBSURFACE_RESERVOIR0_UAV : RT_SUBSURFACE_RESERVOIR1_UAV];
    // Last frame's history at this surface point, bilinear over the four pixels around it that were the same surface
    // (a nearest pick would re-sample the history's residual noise at a new pixel each frame the surface moves).
    Texture2D<float2> motion = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Motion)];
    const float2 at = float2(id.xy) + 0.5f - motion[id.xy] * float2(0.5f, -0.5f) * float2(size) - 0.5f;
    const int2 base = int2(floor(at));
    const float2 f = at - float2(base);
    float4 held = 0.0f.xxxx;
    float heldWeight = 0.0f;
    [unroll]
    for (int tap = 0; tap < 4; ++tap) {
        const int2 o = int2(tap & 1, tap >> 1);
        const int2 back = base + o;
        if (any(back < 0) || any(back >= size)) {
            continue;
        }
        const float w = (o.x ? f.x : 1.0f - f.x) * (o.y ? f.y : 1.0f - f.y);
        const RtSubsurfaceReservoir r = RtSubsurfaceUnpackReservoir(previous[uint(back.y) * perFrame.screenResX + uint(back.x)]);
        const float4 h = previousHistory[uint2(back)];
        if (w > 0.0f && RtSubsurfaceSimilar(r, here.depth, here.normal, perFrame.frameIndex) && all(isfinite(h)) && h.a >= 1.0f) {
            held += h * w;
            heldWeight += w;
        }
    }
    if (heldWeight > 0.05f) {
        const float4 h = held / heldWeight;
        count = sampled ? min(h.a + 1.0f, RT_SUBSURFACE_HISTORY_MAX) : h.a;
        // Fireflies: once the history holds a few frames, a sample brighter than RT_SUBSURFACE_FIREFLY times it and the pixels
        // around it is scaled down to that (biased low by the clipped tail; stable under the one-sample-per-pixel estimate).
        // The history alone would keep a surface dark long after a light reaches it, and a black one black for good: a limit
        // of 0 is no limit.
        const float limit = RT_SUBSURFACE_FIREFLY * max(dot(h.rgb, luminance), aroundLight);
        const float now = dot(estimate, luminance);
        if (h.a >= 4.0f && limit > 0.0f && now > limit) {
            estimate *= limit / now;
        }
        estimate = sampled ? lerp(h.rgb, estimate, 1.0f / count) : h.rgb;
    }
    history[id.xy] = float4(estimate, count);
    RWTexture2D<float4> hdr = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Color::HDRColorTarget)];
    const float4 lit = hdr[id.xy];
    hdr[id.xy] = float4(lit.rgb + estimate * modulation[id.xy].rgb, lit.a);
}
