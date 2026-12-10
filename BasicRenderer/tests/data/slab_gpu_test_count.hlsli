#ifndef SLAB_GPU_TEST_COUNT_HLSLI
#define SLAB_GPU_TEST_COUNT_HLSLI

// The byte size of the case buffer t0, as root constant b0 space9 from SlabGpuHarness.h (RunOnGpu). Root SRVs carry no size,
// so GetDimensions on them is undefined: WARP returned the buffer's size, NVIDIA returns 0.
cbuffer SlabGpuTestSizes : register(b0, space9)
{
    uint g_slabGpuTestCaseBytes;
};

// The number of T elements in t0.
#define SLAB_GPU_TEST_CASE_COUNT(T) (g_slabGpuTestCaseBytes / sizeof(T))

#endif // SLAB_GPU_TEST_COUNT_HLSLI
