// The subsurface passes' test for last frame's data, for dw220_subsurface_frame_stamp.cpp: a reservoir and a moments texel written in
// one frame and read in another.
#define ResourceDescriptorIndex(name) 0u
#define OptionalResourceDescriptorIndex(name) 0u
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "PerPassRootConstants/rayTracedSubsurfaceRootConstants.h"
#include "include/rayTracedSubsurfaceReservoir.hlsli"
#include "include/screenSpaceSubsurface.hlsli"

struct StampCase
{
    float3 normal;
    float depth;
    uint written; // the frame that wrote the pixel
    uint read;    // the frame that reads it
    uint taps;
    uint pad;
};

struct StampResult
{
    uint similar;
    uint empty; // the same test on words never written
    float depth;
    float cosine;
    float weight;
    uint lastFrame;
    float taps;
    uint pad;
};

StructuredBuffer<StampCase> cases : register(t0);
RWStructuredBuffer<StampResult> results : register(u0);

[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const StampCase k = cases[id.x];
    RtSubsurfaceReservoir written;
    written.direction = float3(0.0f, 0.0f, 1.0f);
    written.weight = 2.5f;
    written.depth = k.depth;
    written.normal = k.normal;
    written.frame = k.written;
    const RtSubsurfaceReservoir r = RtSubsurfaceUnpackReservoir(RtSubsurfacePackReservoir(written));
    StampResult result = (StampResult)0;
    result.similar = RtSubsurfaceSimilar(r, k.depth, k.normal, k.read) ? 1u : 0u;
    result.empty = RtSubsurfaceSimilar(RtSubsurfaceUnpackReservoir(uint4(0u, 0u, 0u, 0u)), k.depth, k.normal, k.read) ? 1u : 0u;
    result.depth = r.depth;
    result.cosine = dot(r.normal, k.normal);
    result.weight = r.weight;
    const float w = ScreenSpaceSubsurfacePackTaps(k.taps, k.written);
    result.lastFrame = ScreenSpaceSubsurfaceIsLastFrame(w, k.read) ? 1u : 0u;
    result.taps = ScreenSpaceSubsurfaceTaps(w);
    results[id.x] = result;
}
