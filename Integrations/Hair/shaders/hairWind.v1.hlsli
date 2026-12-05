#ifndef BR_HAIR_WIND_V1_HLSLI
#define BR_HAIR_WIND_V1_HLSLI

// BasicRenderer's hair.wind.v1 (Plugins/Hair/shaders/interfaces/hairWind.v1.hlsli): the ProceduralWind plugin's field,
// through the renderer's consumer-neutral view of it (include/dynamicWindShared.hlsli) and the frame state the plugin
// publishes by name. The frame state's descriptor reaches hair as a root constant, so the interface names no resources;
// its define is HAIR_HOST_HAS_WIND (BrHairShaderInterfaces.cpp).

#include "include/dynamicWindShared.hlsli"

typedef DynamicWindFrameGPU HairWindFrame;

HairWindFrame HairWindLoadFrame(uint frameState)
{
    StructuredBuffer<DynamicWindFrameGPU> frames = ResourceDescriptorHeap[frameState];
    return frames[0];
}

float HairWindFrameStrength(HairWindFrame frame)
{
    return frame.strength;
}

// As a foliage instance's (DynamicWindGust).
float HairWindPhase(uint seed)
{
    return DynamicWindPhase(seed);
}

float3 HairWindSampleVelocity(float3 position, HairWindFrame frame)
{
    return DynamicWindSampleRenderer(position, frame);
}

// On the field's clock: its previous frame's time to this one's.
float HairWindGust(HairWindFrame frame, float frameShare, float phase)
{
    const float windTime = lerp(frame.previousTime, frame.currentTime, frameShare);
    return DynamicWindGust(windTime, frame.gustStrength, phase);
}

#endif // BR_HAIR_WIND_V1_HLSLI
