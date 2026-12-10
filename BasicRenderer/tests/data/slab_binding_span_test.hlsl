// SlabGpuTests: slabBindingSpan.hlsli against include/BasicRenderer/Materials/MaterialBindingSpans.h. Layouts mirror
// SpanCase and SpanResult in SlabGpuTests.cpp. The span table is t1, as Materials::Rows::BindingSpans would be.
#include "MaterialsShaders/include/slabBindingSpan.hlsli"

struct SpanCase
{
    uint offset;
    uint roleMask;
    uint role;
    uint unused;
};

struct SpanResult
{
    uint4 lookup;  // found, index in the span, descriptor, streaming ID
    uint4 decoded; // sampler, the entry's role, UV set, channels (one a byte, x first)
};

#include "slab_gpu_test_count.hlsli"
StructuredBuffer<SpanCase> cases : register(t0);
StructuredBuffer<MaterialBindingSpanEntry> table : register(t1);
RWStructuredBuffer<SpanResult> results : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint count = SLAB_GPU_TEST_CASE_COUNT(SpanCase);
    if (id.x >= count)
    {
        return;
    }
    const SpanCase c = cases[id.x];
    SpanResult r = (SpanResult)0;
    const bool found = MaterialBindingSpanHasRole(c.roleMask, c.role);
    const uint index = MaterialBindingSpanIndex(c.roleMask, c.role);
    r.lookup.x = found ? 1u : 0u;
    r.lookup.y = index;
    if (found)
    {
        const MaterialBindingSpanEntry e = table[c.offset + index];
        const uint4 channels = MaterialBindingEntryChannels(e);
        r.lookup.z = e.descriptorIndex;
        r.lookup.w = e.streamingTextureID;
        r.decoded = uint4(e.samplerIndex, MaterialBindingEntryRole(e), MaterialBindingEntryUvSet(e),
            channels.x | (channels.y << 8u) | (channels.z << 16u) | (channels.w << 24u));
    }
    results[id.x] = r;
}
