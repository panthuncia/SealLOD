#ifndef HOST_MATERIALS_PROGRAM_BINDING_HLSLI
#define HOST_MATERIALS_PROGRAM_BINDING_HLSLI

// A material table row's program binding (BrMaterialPrograms.h): the one lookup the classification, the program bins, the
// blended forward bucket and the path tracer's program hits share.
//   Materials::Programs::Bindings   per row: instance row + 1 (0: not bound), the program's bin, its Reyes bin, its voxel bin
//   Materials::Programs::ProxyRows  per row: the proxy's instance row + 1 (0: none), for a row whose program's Reyes patch,
//                                   voxel variant or path tracing hit group is not live yet (Materials_Cutover.md stage 14b)

#include "include/cbuffers.hlsli"

uint4 MaterialsHostLoadProgramBinding(uint materialDataIndex)
{
    StructuredBuffer<uint4> bindings = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Bindings)];
    return bindings[materialDataIndex];
}

// The instance row + 1 a row evaluates under (0: none): its binding's.
uint MaterialsHostProgramInstance(uint materialDataIndex)
{
    return MaterialsHostLoadProgramBinding(materialDataIndex).x;
}

// For a proxy's variant: the row's proxy instance when it has one, else its binding's. A function of its own, so passes that
// evaluate no proxy name no ProxyRows (the pipeline's slot scan follows calls by name).
uint MaterialsHostProgramProxyInstance(uint materialDataIndex)
{
    StructuredBuffer<uint> proxies = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::ProxyRows)];
    const uint proxy = proxies[materialDataIndex];
    return proxy != 0u ? proxy : MaterialsHostProgramInstance(materialDataIndex);
}

#endif // HOST_MATERIALS_PROGRAM_BINDING_HLSLI
