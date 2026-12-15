#ifndef MATERIALS_MATERIAL_DEBUG_HLSLI
#define MATERIALS_MATERIAL_DEBUG_HLSLI

// The module's material debug views: the view ids and each view's value at a pixel. The host picks the active view and stores
// and displays the value in its own debug target and format; the module calls no host code for it.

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
// Where the program took a declaration's default (Materials_Overhaul_Plan.md §3.3 "Missing"): a provider that had no value at the
// sample (a function or a view returning false, a mesh without the stream), or a `marker` declaration with no provider, which
// marks every sample. A `default` declaration with no provider is the usual case and is not marked. The evaluation's own view:
// a program bin's debug variant notes it (materialProgramEvaluation.hlsli MATERIALS_PROGRAM_DEFAULTS_VIEW).
#define MATERIALS_DEBUG_VIEW_PROVIDER_DEFAULTS 10u
// The view's values: a marked sample, and one that read every provider.
#define MATERIALS_DEBUG_DEFAULT_MARKED float3(1.0f, 0.0f, 1.0f)
#define MATERIALS_DEBUG_DEFAULT_CLEAR float3(0.0f, 0.25f, 0.0f)

// The surface views, from the guide targets every surface writer stores (materialSurfaceGuides.hlsli: compiled programs,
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


#endif // MATERIALS_MATERIAL_DEBUG_HLSLI
