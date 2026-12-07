#ifndef HOST_STOCHASTIC_VISIBILITY_HLSLI
#define HOST_STOCHASTIC_VISIBILITY_HLSLI

// BasicRenderer's stochastic.visibility.v1: one shadow ray for the stochastic lighting module (Plugins/StochasticLighting),
// through CLod's ray tracing scene. Included from StochasticShaders/include/stochasticCommon.hlsli (STOCHASTIC_USES_VISIBILITY).
//
//   bool StochasticHostTraceVisibility(RayDesc ray, float coneSpread)   true where the ray reaches its end unoccluded
//
// The module's root values (STOCHASTIC_HOST_ROOT0..3) hold, from BrStochastic's visibilityRootValues: the TLAS (0), the CLAS
// info (1) and the instance rows (2). What the trace's alpha test reads is declared by BrStochastic's declareVisibility.

#ifndef LIGHTING_NO_VIRTUAL_SHADOW_MAPS
#define LIGHTING_NO_VIRTUAL_SHADOW_MAPS 1
#endif

#define CLOD_RT_INSTANCE_ROWS_SRV STOCHASTIC_HOST_ROOT2

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "include/lighting.hlsli"
#include "include/instanceDrawRecordHelpers.hlsli"
#include "include/materialFlags.hlsli"
#include "include/clodStructs.hlsli"
#include "include/clodPageAccess.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/visibilityPacking.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRayTracingSetupRootConstants.h"
#include "include/clodRayTracingHits.hlsli"

// Shadow rays take the first hit, and skip back faces: a ray leaving a surface would otherwise hit the inside of a coarser
// BVH LOD of that same surface. Double-sided materials' instances disable culling (rayTracingSceneBuild.hlsl).
#ifndef STOCHASTIC_SHADOW_RAY_FLAGS
#define STOCHASTIC_SHADOW_RAY_FLAGS (RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_BACK_FACING_TRIANGLES)
#endif

bool StochasticHostTraceVisibility(RayDesc ray, float coneSpread)
{
    RaytracingAccelerationStructure scene = ResourceDescriptorHeap[STOCHASTIC_HOST_ROOT0];
    StructuredBuffer<CLodRtClasInfo> clasInfo = ResourceDescriptorHeap[STOCHASTIC_HOST_ROOT1];
    const CLodRtHit hit = CLodRtTrace(scene, clasInfo, ray, STOCHASTIC_SHADOW_RAY_FLAGS, 0xFFu, coneSpread);
    return !hit.hit;
}

#endif // HOST_STOCHASTIC_VISIBILITY_HLSLI
