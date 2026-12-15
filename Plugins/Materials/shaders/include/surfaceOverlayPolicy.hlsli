#ifndef MATERIALS_SURFACE_OVERLAY_POLICY_HLSLI
#define MATERIALS_SURFACE_OVERLAY_POLICY_HLSLI

// Overlay weight policies (Materials/OverlaySources.h; OverlayWeight is the CPU twin): from the record's policy and parameters
// (weight, offset, band) and the sample's distance below the source's surface.
#define MATERIALS_OVERLAY_POLICY_CONSTANT 0u
#define MATERIALS_OVERLAY_POLICY_HEIGHT 1u

float MaterialsOverlayWeight(uint policy, float4 params, float distance)
{
    const float weight = saturate(params.x);
    if (policy != MATERIALS_OVERLAY_POLICY_HEIGHT)
    {
        return weight;
    }
    const float x = distance - params.y;
    const float ramp = params.z > 0.0f ? saturate(x / params.z) : (x >= 0.0f ? 1.0f : 0.0f);
    return weight * ramp;
}

#endif // MATERIALS_SURFACE_OVERLAY_POLICY_HLSLI
