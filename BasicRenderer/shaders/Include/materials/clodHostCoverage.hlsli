#ifndef BR_CLOD_HOST_COVERAGE_HLSLI
#define BR_CLOD_HOST_COVERAGE_HLSLI

// A material table row's coverage (MaterialCoverageInfo, PerMaterialCoverageCB in ShaderBuffers.h; docs/material/Materials_Cutover.md
// stage 10): what the raster, software raster and ray alpha tests read, and the raster flags CLod decides by. Coverage is factor x
// read 0's channel x read 1's channel at the row's UV transform of the cluster's UV, against cutoff.

#include "include/structs.hlsli"

MaterialCoverageInfo ClodHostLoadCoverage(uint rasterMaterial)
{
    StructuredBuffer<MaterialCoverageInfo> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialCoverageBuffer)];
    return rows[rasterMaterial];
}

uint ClodHostCoverageChannel(MaterialCoverageInfo coverage, uint read)
{
    return (coverage.reads >> (MATERIAL_COVERAGE_CHANNEL_SHIFT + 2u * read)) & 3u;
}

#endif // BR_CLOD_HOST_COVERAGE_HLSLI
