// The bounds invalidation's kernel for d281_static_bounds_gpu.cpp, which renames the entry it wants to CSMain on the command line. A
// slot name is its heap index, in the order of the test's Slot.
#define ResourceDescriptorIndex(name) (name)
#define OptionalResourceDescriptorIndex(name) (name)
namespace Vsm
{
    enum Slot : uint
    {
        Frame, ClipmapInfo, SliceCameras,
        // The test's own.
        TestBounds, TestDirtyFlags, TestMetadata, TestStats, TestPageTable,
        // Named by entries the test does not run.
        ViewSlices, PhysicalPageInfo, PageTable, PhysicalPages
    };
}
#include "VsmShaders/vsmPageManagement.hlsl"

// Maps every page of the sun's first clip and of the first local face's slices to a physical page of its own, with valid content.
// Dispatched over the table, a group layer for each slice: 0 the clip, then the face's.
[numthreads(8, 8, 1)]
void TestFillPageTableCSMain(uint3 id : SV_DispatchThreadID)
{
    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[Vsm::TestPageTable];
    const uint slice = id.z == 0u ? 0u : kVsmFirstLocalSlice + id.z - 1u;
    const uint page = (id.z * kVsmMaxPageTableResolution + id.y) * kVsmMaxPageTableResolution + id.x;
    pageTable[uint3(id.xy, slice)] = kVsmAllocatedMask | kVsmContentValidMask | page;
}
