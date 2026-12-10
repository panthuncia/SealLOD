#ifndef CLOD_RAY_TRACING_REFLECTION_HIT_HLSLI
#define CLOD_RAY_TRACING_REFLECTION_HIT_HLSLI

#include "include/reflections/rayTracedReflectionHitRecord.hlsli"

float3 CLodRtSampleEnvironment(float3 direction, float perceptualRoughness)
{
    ConstantBuffer<PerFrameBuffer> frame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<EnvironmentInfo> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::InfoBuffer)];
    TextureCube<float4> prefiltered = ResourceDescriptorHeap[environments[frame.activeEnvironmentIndex].prefilteredCubemapDescriptorIndex];
    uint width = 1u;
    uint height = 1u;
    uint mips = 1u;
    prefiltered.GetDimensions(0u, width, height, mips);
    return prefiltered.SampleLevel(g_linearClamp, direction, saturate(perceptualRoughness) * float(mips - 1u)).rgb;
}

#endif // CLOD_RAY_TRACING_REFLECTION_HIT_HLSLI
