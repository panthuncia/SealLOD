// The transmission background (D160; TransmissionBackgroundPass.h; Materials_Overhaul_Plan.md §11.7, OP10.9): what raster's forward
// bucket sees through a thick specular transmission (clodHostShade.hlsli ClodHostRefractedBackground). After deferred shading (and the
// subsurface passes), before the transparent tail: rgb the opaque HDR image, a its linear depth (mip 0; the downsampled mips average
// it and are read for colour only). The mips are 2 x 2 box averages, the blur KHR's sample viewer and Substrate's rough refraction
// take for a rough interface (the mip from the roughness and the IOR).
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "PerPassRootConstants/transmissionBackgroundRootConstants.h"

// Mip 0: the HDR target and the linear depth.
[numthreads(8, 8, 1)]
void TransmissionBackgroundCopyCS(uint3 id : SV_DispatchThreadID)
{
    const uint2 size = uint2(TRANSMISSION_BACKGROUND_SOURCE_SIZE & 0xffffu, TRANSMISSION_BACKGROUND_SOURCE_SIZE >> 16);
    if (any(id.xy >= size))
    {
        return;
    }
    Texture2D<float4> hdr = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Color::HDRColorTarget)];
    Texture2D<float> depths = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    RWTexture2D<float4> target = ResourceDescriptorHeap[TRANSMISSION_BACKGROUND_TARGET0_UAV];
    target[id.xy] = float4(max(hdr.Load(int3(id.xy, 0)).rgb, 0.0f), depths.Load(int3(id.xy, 0)));
}

groupshared float4 gs_transmissionBackground[16][16];

void TransmissionBackgroundStore(uint descriptor, uint2 size, uint level, uint2 p, float4 v)
{
    if (descriptor == 0xffffffffu)
    {
        return;
    }
    const uint2 levelSize = max(size >> level, 1u);
    if (all(p < levelSize))
    {
        RWTexture2D<float4> target = ResourceDescriptorHeap[descriptor];
        target[p] = v;
    }
}

// Five mips below the source mip: a group reduces 32 x 32 source texels to one.
[numthreads(16, 16, 1)]
void TransmissionBackgroundDownsampleCS(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    const uint2 size = uint2(TRANSMISSION_BACKGROUND_SOURCE_SIZE & 0xffffu, TRANSMISSION_BACKGROUND_SOURCE_SIZE >> 16);
    Texture2D<float4> source = ResourceDescriptorHeap[TRANSMISSION_BACKGROUND_SOURCE_SRV];
    const int2 last = int2(size) - 1;
    const int2 p = int2(group.xy * 32u + thread.xy * 2u);
    float4 v = source.Load(int3(min(p, last), 0)) + source.Load(int3(min(p + int2(1, 0), last), 0))
        + source.Load(int3(min(p + int2(0, 1), last), 0)) + source.Load(int3(min(p + int2(1, 1), last), 0));
    v *= 0.25f;
    TransmissionBackgroundStore(TRANSMISSION_BACKGROUND_TARGET0_UAV, size, 1u, group.xy * 16u + thread.xy, v);
    gs_transmissionBackground[thread.x][thread.y] = v;

    const uint targets[4] = { TRANSMISSION_BACKGROUND_TARGET1_UAV, TRANSMISSION_BACKGROUND_TARGET2_UAV, TRANSMISSION_BACKGROUND_TARGET3_UAV,
        TRANSMISSION_BACKGROUND_TARGET4_UAV };
    [unroll]
    for (uint level = 0u; level < 4u; ++level)
    {
        GroupMemoryBarrierWithGroupSync();
        const uint width = 8u >> level;
        const bool active = all(thread.xy < width);
        float4 r = 0.0f.xxxx;
        if (active)
        {
            const uint2 q = thread.xy * 2u;
            r = 0.25f * (gs_transmissionBackground[q.x][q.y] + gs_transmissionBackground[q.x + 1u][q.y]
                + gs_transmissionBackground[q.x][q.y + 1u] + gs_transmissionBackground[q.x + 1u][q.y + 1u]);
            TransmissionBackgroundStore(targets[level], size, level + 2u, group.xy * width + thread.xy, r);
        }
        GroupMemoryBarrierWithGroupSync();
        if (active)
        {
            gs_transmissionBackground[thread.x][thread.y] = r;
        }
    }
}
