#ifndef MATERIALS_MATERIAL_OVERLAY_TYPES_HLSLI
#define MATERIALS_MATERIAL_OVERLAY_TYPES_HLSLI

// What an overlay source reads (Materials/OverlaySources.h; materialOverlay.hlsli): the pixel's surface as the host gives it
// (the compose pass's host hook, materialOverlayCompose.hlsl), and its object's overlay record.

struct MaterialsOverlayQuery
{
    float3 positionWS; // world
    float3 dpdxWS;     // its screen gradients (a ray's cone footprint; zero where the host has none), for sources that filter
    float3 dpdyWS;
    float3 normalWS;  // the shading normal before the program's (interpolated), unit, toward the viewer
    float3 viewWS;    // unit, from the sample toward the viewer (the view-depth policy's ray)
    uint2 pixel;       // the sample's pixel
    float linearDepth; // view depth
};

#define MATERIALS_OVERLAY_FLAG_LIGHT_AT_SOURCE 1u // Materials/OverlaySources.h kOverlayFlagLightAtSource

// An overlay record (PackOverlayRecord): row 0 (source id, policy, flags, thickness), row 1 the policy's (weight, offset, band,
// 0), rows 2 and 3 the source's parameters.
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
