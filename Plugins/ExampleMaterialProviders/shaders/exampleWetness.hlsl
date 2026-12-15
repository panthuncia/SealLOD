// The example module's wetness pass (include/ExampleMaterialProviders/ExampleProviders.h): writes the world-planar view
// example.wetness's resources. Every frame, thread (0, 0) writes the state (availability and the planar rows) and the fallback
// texel; while wetness is on, every thread writes one texel of the texture (CPU twin: WetnessTexelTwin).
//
// Root constants (src/ExampleProviders.cpp):
//   UintRootConstant0      ExampleProviders::Wetness, RWTexture2D<float4>
//   UintRootConstant1      ExampleProviders::WetnessFallback, RWTexture2D<float4> (1 x 1)
//   UintRootConstant2      ExampleProviders::WetnessState, RWStructuredBuffer<uint4> (3 rows)
//   UintRootConstant3      1 while wetness is on (the texture is written and valid this frame)
//   UintRootConstant4      the texture's resolution
//   UintRootConstant5      the pattern's phase (float)
//   UintRootConstant6..13  the planar rows U and V (floats)
#include "ORGModuleServices/Modules/orgModuleAbi.hlsli"

static const float kExampleWetnessFallback = 0.5f; // kWetnessFallback

[numthreads(8, 8, 1)]
void ExampleWetnessCS(uint3 id : SV_DispatchThreadID)
{
    const uint enabled = UintRootConstant3;
    const uint resolution = UintRootConstant4;
    if (all(id.xy == 0u))
    {
        RWStructuredBuffer<uint4> state = ResourceDescriptorHeap[UintRootConstant2];
        state[0] = uint4(enabled, resolution, 0u, 0u);
        state[1] = uint4(UintRootConstant6, UintRootConstant7, UintRootConstant8, UintRootConstant9);
        state[2] = uint4(UintRootConstant10, UintRootConstant11, UintRootConstant12, UintRootConstant13);
        RWTexture2D<float4> fallback = ResourceDescriptorHeap[UintRootConstant1];
        fallback[uint2(0u, 0u)] = float4(kExampleWetnessFallback, 0.0f, 0.0f, 1.0f);
    }
    if (enabled == 0u || any(id.xy >= resolution))
    {
        return;
    }
    const float2 uv = (float2(id.xy) + 0.5f) / float(resolution);
    const float phase = asfloat(UintRootConstant5);
    const float tau = 6.283185307179586f;
    const float w = 0.5f + 0.5f * sin(tau * (3.0f * uv.x + phase)) * cos(tau * 3.0f * uv.y);
    RWTexture2D<float4> wetness = ResourceDescriptorHeap[UintRootConstant0];
    wetness[id.xy] = float4(w, 0.0f, 0.0f, 1.0f);
}
