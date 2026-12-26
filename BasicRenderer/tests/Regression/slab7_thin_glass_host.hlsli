// MaterialsCodegenGpuTests' host with every texture white. A generated program samples each texture role it has, bound or not; the renderer
// binds white for an absent texture, where MaterialsCodegenGpuTests' host answers with its procedural texel.
#ifndef REVIEW7_SLAB_THIN_GLASS_HOST_HLSLI
#define REVIEW7_SLAB_THIN_GLASS_HOST_HLSLI

#define MaterialsHostSampleRole MaterialsHostSampleRoleProcedural
#include "MaterialsHost/materials_program_host.hlsli"
#undef MaterialsHostSampleRole

float4 MaterialsHostSampleRole(MaterialsHostSample s, MaterialBindingSpanEntry entry, uint role, uint sampleId, float2 uv, float2 ddx, float2 ddy)
{
    return 1.0f.xxxx;
}

#endif
