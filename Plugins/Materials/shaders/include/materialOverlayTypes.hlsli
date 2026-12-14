#ifndef MATERIALS_MATERIAL_OVERLAY_TYPES_HLSLI
#define MATERIALS_MATERIAL_OVERLAY_TYPES_HLSLI

// What an overlay source reads (Materials/OverlaySources.h; materialOverlay.hlsli): the sample as the host gives it, and the
// instance's overlay record. Declared before the program host, which implements
//   bool MaterialsHostOverlayQuery(MaterialsHostSample s, out MaterialsOverlayQuery q)
// (false: the sample has no place in the world, such as a point).

struct MaterialsOverlayQuery
{
    float3 positionWS; // world
    float3 dpdxWS;     // its screen gradients (a ray's cone footprint; zero where the host has none), for sources that filter
    float3 dpdyWS;
    float3 normalWS;  // the shading normal before the program's (interpolated), unit, toward the viewer
    uint2 pixel;       // the sample's pixel (a ray's launch pixel)
    float linearDepth; // view depth (a ray's hit distance)
};

// An overlay record (PackOverlayRecord): row 0 (source id, policy, flags, thickness), row 1 the policy's (weight, offset, band,
// height scale), rows 2 and 3 the source's parameters.
struct MaterialsOverlayRecord
{
    uint sourceId;
    uint policy;
    uint flags;
    float thickness;
    float4 policyParams;
    float4 a;
    float4 b;
};

#endif // MATERIALS_MATERIAL_OVERLAY_TYPES_HLSLI
