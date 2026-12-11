#ifndef MATERIALS_MATERIAL_DEBUG_HLSLI
#define MATERIALS_MATERIAL_DEBUG_HLSLI

// materials.debug.v1: where the module's material debug views go. The host picks the active view, as the transparency
// module's oit.debug does; the module computes the view's value per pixel and the host stores and displays it in its own
// debug target and format. The host implements (MaterialsHost/materials_debug.hlsli):
//
//   uint MaterialsHostDebugView()          the active material view, a MATERIALS_DEBUG_VIEW_* value (NONE: none of the
//                                          module's views is shown)
//   void MaterialsHostWriteDebugValue(uint2 pixel, float3 value)   a colour-valued view's value at a pixel
//   void MaterialsHostWriteDebugMip(uint2 pixel, uint mip, uint maxMip)   the selected-mip view's value (mip of maxMip)

#define MATERIALS_DEBUG_VIEW_NONE 0u
#define MATERIALS_DEBUG_VIEW_NORMAL 1u            // the shading normal, world space, as n * 0.5 + 0.5
#define MATERIALS_DEBUG_VIEW_METALLIC 2u
#define MATERIALS_DEBUG_VIEW_ROUGHNESS 3u
#define MATERIALS_DEBUG_VIEW_EMISSIVE 4u
#define MATERIALS_DEBUG_VIEW_AO 5u
#define MATERIALS_DEBUG_VIEW_GEOMETRIC_HEIGHT 6u  // the height map's sample at the pixel
#define MATERIALS_DEBUG_VIEW_SELECTED_MIP 7u      // the finest mip the material's samples selected
#define MATERIALS_DEBUG_VIEW_PARALLAX_PIXELS 8u   // where parallax displaced the UVs
#define MATERIALS_DEBUG_VIEW_BASE_COLOR 9u        // the base colour (albedo), linear

// The surface views, from the guide targets every surface writer stores (materialSurfaceIdentity.hlsli: compiled programs,
// contributors, the terrain and the transitional writer; surfaceRecord.hlsli MaterialsEncodeTree), so one implementation shows
// every writer's pixels. The host reads the targets after material evaluation (BR: the deferred pass). The guide holds the base
// closures' diffuse albedo and F0 and the top closures' normal and roughness, so metallic and the base colour are rebuilt:
// metallic m = (F - 0.04) / (F - 0.04 + D) over the luminances of F0 and the diffuse albedo (1 for a metal's D = 0, 0 for a
// dielectric's F0 = 0.04), and the base colour is D + m F0 (the albedo of a dielectric, F0 of a metal). False for the views
// the guide does not hold (geometric height, selected mip, parallax pixels: the evaluation's own).
bool MaterialsDebugViewFromSurface(uint view, float4 baseColorOpacity, float4 normalRoughness, float4 specularAo, float4 emissive,
    out float3 value)
{
    const float3 diffuse = baseColorOpacity.rgb;
    const float3 f0 = specularAo.rgb * specularAo.rgb; // stored as sqrt(F0)
    const float3 luminance = float3(0.2126f, 0.7152f, 0.0722f);
    const float specular = max(dot(f0, luminance) - 0.04f, 0.0f);
    const float metallic = saturate(specular / max(specular + dot(diffuse, luminance), 1.0e-4f));
    switch (view)
    {
    case MATERIALS_DEBUG_VIEW_NORMAL:
        value = normalRoughness.xyz * 0.5f + 0.5f;
        return true;
    case MATERIALS_DEBUG_VIEW_BASE_COLOR:
        value = saturate(diffuse + metallic * f0);
        return true;
    case MATERIALS_DEBUG_VIEW_METALLIC:
        value = metallic.xxx;
        return true;
    case MATERIALS_DEBUG_VIEW_ROUGHNESS:
        value = normalRoughness.www;
        return true;
    case MATERIALS_DEBUG_VIEW_EMISSIVE:
        value = emissive.rgb;
        return true;
    case MATERIALS_DEBUG_VIEW_AO:
        value = specularAo.aaa;
        return true;
    default:
        value = 0.0f.xxx;
        return false;
    }
}

#include "MaterialsHost/materials_debug.hlsli"

#endif // MATERIALS_MATERIAL_DEBUG_HLSLI
