#ifndef MATERIALS_SURFACE_RECORD_ALLOCATION_HLSLI
#define MATERIALS_SURFACE_RECORD_ALLOCATION_HLSLI

// Records for surface writers that place them per wave (the tail region after the compiled program bins' records,
// Materials_Program_Bins.md): one atomic per wave on the pool's cursor. The wave's complex lanes share a record size R, the
// largest of their bounds, and take records 0..k-1 of the wave's blocks of 32. The pool is content-sized (SurfaceContract.h): a
// wave whose records do not fit gets none, and its complex pixels are stored as their simple projection until the host has grown
// it. Writers: a host's own surface writes (BasicRenderer has none since OP7.2, when terrain became a program).
//
// The includer defines MATERIALS_RECORD_POOL_STORE (surfaceRecord.hlsli) before including this. The pool and cursor are read by
// the module's names (surfaceTargets.hlsli).

#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/surfaceRecord.hlsli"

// The record words MaterialsEncodeTree writes for a tree of a base, an optional coat and an optional fuzz layer
// (Materials_Storage_Layout.md §4): the shape word, a fraction word per split, the payloads, the extra bases and the glint. The
// fuzz shares the normal of the interface beneath it and the guide closure is the coat when there is one, so the only extra basis
// is the base's normal when it differs from the coat's (the encoder's 1e-6 rule, counted with a margin so the size is never
// short).
uint MaterialSurfaceRecordWords(bool hasCoat, bool hasFuzz, bool hasGlint, bool registered, float3 normal, float3 coatNormal)
{
    const uint n = 1u + (hasCoat ? 1u : 0u) + (hasFuzz ? 1u : 0u);
    uint words = 1u + (n - 1u);
    words += MATERIALS_RECORD_SLAB_WORDS + (registered ? SLAB_REGISTERED_RECORD_WORDS : 0u); // a registered kind's widest record
    words += hasCoat ? MATERIALS_RECORD_SLAB_WORDS : 0u;
    words += hasFuzz ? MATERIALS_RECORD_FUZZ_WORDS : 0u;
    words += hasCoat && dot(normalize(coatNormal), normalize(normal)) < 1.0f - 0.5e-6f ? 1u : 0u; // a margin over the encoder's test
    words += hasGlint ? MATERIALS_RECORD_GLINT_WORDS : 0u;
    return words;
}

// The wave's records for its complex lanes; every lane of the wave calls it. bound: this lane's record words (0 for a simple
// lane). True for a complex lane that has a record, at offset.
bool MaterialSurfaceAllocateRecord(bool complexPixel, uint bound, out uint offset)
{
    offset = 0u;
    const uint complexLanes = WaveActiveCountBits(complexPixel);
    if (complexLanes == 0u)
    {
        return false;
    }
    const uint recordWords = WaveActiveMax(complexPixel ? bound : 0u);
    const uint blockWords = MATERIALS_RECORD_BLOCK * recordWords;
    const uint waveWords = ((complexLanes + MATERIALS_RECORD_BLOCK - 1u) / MATERIALS_RECORD_BLOCK) * blockWords;
    uint waveBase = 0u;
    if (WaveIsFirstLane())
    {
        RWStructuredBuffer<uint> cursor = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordCursor)];
        InterlockedAdd(cursor[0], waveWords, waveBase);
    }
    waveBase = WaveReadLaneFirst(waveBase);
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordPool)];
    uint poolWords;
    uint poolStride;
    pool.GetDimensions(poolWords, poolStride);
    const bool fits = waveBase + waveWords <= poolWords;
    offset = MaterialsRecordOffset(waveBase, WavePrefixCountBits(complexPixel), recordWords);
    return complexPixel && fits;
}

#endif // MATERIALS_SURFACE_RECORD_ALLOCATION_HLSLI
