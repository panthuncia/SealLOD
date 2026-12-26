#ifndef RAY_TRACED_SUBSURFACE_RESERVOIR_HLSLI
#define RAY_TRACED_SUBSURFACE_RESERVOIR_HLSLI

// What the ray traced subsurface pass's two entries share (OP10.7; Lighting/rayTracedSubsurface.hlsl traces,
// Lighting/rayTracedSubsurfaceResolve.hlsl accumulates): the reservoirs' format and last frame's pixel.
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/slabPixelLists.hlsli"

uint RtSubsurfacePackUnit(float3 v)
{
    // Octahedral, 16 bits per axis.
    v /= max(abs(v.x) + abs(v.y) + abs(v.z), 1.0e-20f);
    float2 e = v.z >= 0.0f ? v.xy : (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
    const uint2 q = uint2(round(saturate(e * 0.5f + 0.5f) * 65535.0f));
    return q.x | (q.y << 16);
}

float3 RtSubsurfaceUnpackUnit(uint packed)
{
    const float2 e = float2(packed & 0xffffu, packed >> 16) / 65535.0f * 2.0f - 1.0f;
    float3 v = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (v.z < 0.0f) {
        v.xy = (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
    }
    return normalize(v);
}

// A reservoir (16 bytes): x the direction in the entry's frame (t, b, n; z the cosine into the medium), y its weight W, z the
// pixel's linear depth (0: no subsurface pixel) with the low 8 bits of its frame's index in place of its own, w its normal. M is 1.
struct RtSubsurfaceReservoir
{
    float3 direction;
    float weight;
    float depth;
    float3 normal;
    uint frame; // the low 8 bits of the frame index it was written in
};

#define RT_SUBSURFACE_FRAME_MASK 0xffu

uint4 RtSubsurfacePackReservoir(RtSubsurfaceReservoir r)
{
    return uint4(RtSubsurfacePackUnit(r.direction), asuint(r.weight),
        (asuint(r.depth) & ~RT_SUBSURFACE_FRAME_MASK) | (r.frame & RT_SUBSURFACE_FRAME_MASK), RtSubsurfacePackUnit(r.normal));
}

RtSubsurfaceReservoir RtSubsurfaceUnpackReservoir(uint4 words)
{
    RtSubsurfaceReservoir r;
    r.direction = RtSubsurfaceUnpackUnit(words.x);
    r.weight = asfloat(words.y);
    r.depth = asfloat(words.z & ~RT_SUBSURFACE_FRAME_MASK);
    r.frame = words.z & RT_SUBSURFACE_FRAME_MASK;
    r.normal = RtSubsurfaceUnpackUnit(words.w);
    return r;
}

// Whether last frame's pixel stands for the same surface: written last frame (only subsurface pixels are written, so a reservoir can
// be older), its depth within 5% and its normal within about 25 degrees.
bool RtSubsurfaceSimilar(RtSubsurfaceReservoir r, float depth, float3 normal, uint frameIndex)
{
    return r.frame == ((frameIndex - 1u) & RT_SUBSURFACE_FRAME_MASK) && r.depth > 0.0f && isfinite(r.depth) &&
        abs(r.depth - depth) <= 0.05f * depth && dot(r.normal, normal) > 0.9f;
}

// The pixel a thread takes: the deferred classification's subsurface pixel list (every SUBSURFACE pixel, any class;
// OP10.8), 64 to a group, or the grid when RT_SUBSURFACE_LIST_BASE is ~0u.
bool RtSubsurfaceThreadPixel(uint3 groupId, uint3 groupThreadId, uint3 dispatchThreadId, out uint2 pixel)
{
    if (RT_SUBSURFACE_LIST_BASE == 0xFFFFFFFFu) {
        pixel = dispatchThreadId.xy;
        return true;
    }
    return SlabListPixel(RT_SUBSURFACE_LIST_SRV, SLAB_LIST_SUBSURFACE, RT_SUBSURFACE_LIST_BASE, groupId.xy, groupThreadId.xy, pixel);
}

// The pixel position last frame (Builtin::Surface::Motion is the NDC change, current minus previous).
int2 RtSubsurfacePreviousPixel(uint2 pixel, float2 resolution)
{
    Texture2D<float2> motion = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Motion)];
    const float2 m = motion[pixel];
    return int2(floor(float2(pixel) + 0.5f - m * float2(0.5f, -0.5f) * resolution));
}

#endif // RAY_TRACED_SUBSURFACE_RESERVOIR_HLSLI
