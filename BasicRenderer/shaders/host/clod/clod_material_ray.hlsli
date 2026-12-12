#ifndef HOST_CLOD_MATERIAL_RAY_HLSLI
#define HOST_CLOD_MATERIAL_RAY_HLSLI

// The ray tracing part of the CLod host material interface (listed in CLodHost/clod_material.hlsli): the any-hit alpha test, the
// micromap identity, and the streaming requests ray alpha tests need.
//
// With the coverage dispatch (MATERIALS_COVERAGE_DISPATCH; clodHostRayMaterial.hlsli) a hit's raster sample carries every field a
// programmable coverage may read (the dispatch's defines set CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS to all of them, since a pass may
// include clodRasterSample.hlsli before this); which ones a hit fills is the material row's (ClodHostRaySampleRequirements).
#include "CLodShaders/include/clodRasterSample.hlsli"

#include "include/materials/clodHostRayMaterial.hlsli"

#endif // HOST_CLOD_MATERIAL_RAY_HLSLI
