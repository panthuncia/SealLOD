#ifndef MATERIALS_SURFACE_OVERLAY_POLICY_HLSLI
#define MATERIALS_SURFACE_OVERLAY_POLICY_HLSLI

// Overlay weight policies (Materials/OverlaySources.h; OverlayPolicyDistance and OverlayWeight are the CPU twins): from the
// record's policy and parameters (weight, offset, band) and the sample's distance below the source's surface.
#define MATERIALS_OVERLAY_POLICY_CONSTANT 0u
#define MATERIALS_OVERLAY_POLICY_HEIGHT 1u
#define MATERIALS_OVERLAY_POLICY_VIEW_DEPTH 2u
#define MATERIALS_OVERLAY_VIEW_COSINE_FLOOR 1.0e-3f // Materials/OverlaySources.h kOverlayViewCosineFloor

// The distance the policy ramps: the vertical distance d for Constant and Height; for ViewDepth, the distance along the view ray
// to the source's surface taken locally as the plane of its normal n (unit): d n.y / max(n . v, floor), v unit toward the viewer.
float MaterialsOverlayPolicyDistance(uint policy, float distance, float3 normal, float3 view)
{
    if (policy != MATERIALS_OVERLAY_POLICY_VIEW_DEPTH)
    {
        return distance;
    }
    const float cosine = max(normal.x * view.x + normal.y * view.y + normal.z * view.z, MATERIALS_OVERLAY_VIEW_COSINE_FLOOR);
    return distance * normal.y / cosine;
}

float MaterialsOverlayWeight(uint policy, float4 params, float distance)
{
    const float weight = saturate(params.x);
    if (policy != MATERIALS_OVERLAY_POLICY_HEIGHT && policy != MATERIALS_OVERLAY_POLICY_VIEW_DEPTH)
    {
        return weight;
    }
    const float x = distance - params.y;
    const float ramp = params.z > 0.0f ? saturate(x / params.z) : (x >= 0.0f ? 1.0f : 0.0f);
    return weight * ramp;
}

#endif // MATERIALS_SURFACE_OVERLAY_POLICY_HLSLI
