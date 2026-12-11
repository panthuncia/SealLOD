#ifndef MATERIALS_MATERIAL_SURFACE_HLSLI
#define MATERIALS_MATERIAL_SURFACE_HLSLI

// Closure 0 from a base colour and a metalness with OpenPBR's defaults (Materials_Module_Plan.md stage 7): the slab's base layer
// (MakeSlabMaterialBaseOpenPBRDefaults), and the slab storage that holds the rest. BasicRenderer's terrain builds its closure with
// it (Materials_Cutover.md C5); compiled programs build theirs in their kernel.

#include "MaterialsShaders/include/slabTypes.hlsli"
#include "MaterialsShaders/include/slabStorage.hlsli"

float OpenPBRIorToF0(float ior)
{
    const float safeIor = max(ior, 1.0f);
    const float f = (safeIor - 1.0f) / (safeIor + 1.0f);
    return f * f;
}

float OpenPBRIorFromF0(float f0)
{
    const float safeF0 = min(saturate(f0), 0.9999f);
    const float sqrtF0 = sqrt(safeF0);
    return (1.0f + sqrtF0) / max(1.0f - sqrtF0, 1.0e-4f);
}

float OpenPBRApplySpecularWeightToIor(float ior, float specularWeight)
{
    const float unscaledF0 = OpenPBRIorToF0(ior);
    const float scaledF0 = min(unscaledF0 * saturate(specularWeight), 0.9999f);
    return OpenPBRIorFromF0(scaledF0);
}

// Closure 0: the slab's base layer (slabClosureSlab.hlsli: one GGX lobe with Schlick Fresnel from an RGB F0, F90 from F0, over an
// EON diffuse), from a base colour, a metalness and OpenPBR's other parameters. The terrain's evaluation stores it and its ray hits fill
// their fragment from it (terrainMaterial.hlsli FillFragmentInfoFromBase). Metalness mixes the endpoints' parameters (TG 8.1):
// with B = base_color * base_weight, the diffuse albedo is B (1 - m) and
// F0 = lerp(specular_color * F0(ior, specular_weight applied), B * specular_color, m). The coat's F0 comes from coat_ior.
struct SlabMaterialBase
{
    float3 diffuseAlbedo;
    float3 f0;
    float diffuseRoughness; // EON sigma: OpenPBR's base_diffuse_roughness.
    float coatF0;
    float coatDarkening; // OpenPBR coat_darkening (the dielectric cover's darkening)
};

// Closure 0 from a base colour and a metalness, with OpenPBR's defaults for the rest (OpenPBRMaterialParameters in
// MaterialDescription.h: base_weight 1, specular_color 1, specular_ior 1.5, specular_weight 1, base_diffuse_roughness 0, coat_ior
// 1.6, coat_darkening 1). BasicRenderer's terrain, which has no material parameters beyond these, builds its closure with it.
SlabMaterialBase MakeSlabMaterialBaseOpenPBRDefaults(float3 albedo, float metallic)
{
    const float3 specularColor = 1.0f.xxx;
    const float3 weightedBaseColor = saturate(albedo);
    const float3 dielectricF0 = saturate(specularColor * OpenPBRIorToF0(OpenPBRApplySpecularWeightToIor(1.5f, 1.0f)));
    const float3 metalF0 = saturate(weightedBaseColor * specularColor);
    const float metalness = saturate(metallic);
    SlabMaterialBase base;
    base.diffuseAlbedo = weightedBaseColor * (1.0f - metalness);
    base.f0 = lerp(dielectricF0, metalF0, metalness);
    base.diffuseRoughness = 0.0f;
    base.coatF0 = OpenPBRIorToF0(1.6f);
    base.coatDarkening = 1.0f;
    return base;
}

#endif // MATERIALS_MATERIAL_SURFACE_HLSLI
