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

// The UV set the row's coverage samples (OP6.1), in both the raster and the ray interface: CLod decodes this stream for every
// alpha test of the raster material, the rasterizers' and ray any-hit's. A set the cluster lacks decodes to zero.
uint ClodHostCoverageUvSet(uint rasterMaterial)
{
    return (ClodHostLoadCoverage(rasterMaterial).reads >> MATERIAL_COVERAGE_UV_SET_SHIFT) & MATERIAL_COVERAGE_UV_SET_MASK;
}

uint ClodHostCoverageChannel(MaterialCoverageInfo coverage, uint read)
{
    return (coverage.reads >> (MATERIAL_COVERAGE_CHANNEL_SHIFT + 2u * read)) & 3u;
}

#endif // BR_CLOD_HOST_COVERAGE_HLSLI
