#ifndef MATERIALS_MATERIAL_SURFACE_HLSLI
#define MATERIALS_MATERIAL_SURFACE_HLSLI

// Closure 0 from a base colour, a metalness and an OpenPBR row (Materials_Module_Plan.md stage 7): the slab's base layer
// (MakeSlabMaterialBaseFromRow), and the slab storage that holds the rest. BasicRenderer's terrain builds its closure with it
// (Materials_Cutover.md C5); compiled programs build theirs in their kernel.

#include "MaterialsShaders/include/slabTypes.hlsli"
#include "MaterialsShaders/include/slabStorage.hlsli"

// OpenPBR's defaults (OpenPBRMaterialParameters in MaterialDescription.h): the row of a surface with none.
OpenPBRMaterialInfo DefaultOpenPBRMaterialInfo()
{
    OpenPBRMaterialInfo info = (OpenPBRMaterialInfo)0;
    info.baseWeight = 1.0f;
    info.baseColor = 0.8f.xxx;
    info.subsurfaceColor = 0.8f.xxx;
    info.subsurfaceRadius = 1.0f;
    info.subsurfaceRadiusScale = float3(1.0f, 0.5f, 0.25f);
    info.specularWeight = 1.0f;
    info.specularColor = 1.0f.xxx;
    info.specularRoughness = 0.3f;
    info.specularIor = 1.5f;
    info.specularAnisotropyRotationCosSin = float2(1.0f, 0.0f);
    info.coatColor = 1.0f.xxx;
    info.coatIor = 1.6f;
    info.coatDarkening = 1.0f;
    info.coatAnisotropyRotationCosSin = float2(1.0f, 0.0f);
    info.fuzzColor = 1.0f.xxx;
    info.fuzzRoughness = 0.5f;
    info.transmissionColor = 1.0f.xxx;
    info.transmissionDispersionAbbeNumber = 20.0f;
    info.thinFilmThickness = 0.5f;
    info.thinFilmIor = 1.4f;
    info.emissionColor = 1.0f.xxx;
    info.geometryOpacity = 1.0f;
    return info;
}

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
// EON diffuse), from a base colour, a metalness and an OpenPBR row. The terrain's evaluation stores it and its ray hits fill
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

// Closure 0 from a base colour, a metalness and an OpenPBR row. A surface with no material row (BasicRenderer's terrain) passes
// DefaultOpenPBRMaterialInfo().
SlabMaterialBase MakeSlabMaterialBaseFromRow(float3 albedo, float metallic, OpenPBRMaterialInfo row)
{
    const float3 specularColor = saturate(row.specularColor);
    const float3 weightedBaseColor = saturate(albedo * saturate(row.baseWeight));
    const float3 dielectricF0 = saturate(specularColor * OpenPBRIorToF0(OpenPBRApplySpecularWeightToIor(row.specularIor, saturate(row.specularWeight))));
    const float3 metalF0 = saturate(weightedBaseColor * specularColor);
    const float metalness = saturate(metallic);
    SlabMaterialBase base;
    base.diffuseAlbedo = weightedBaseColor * (1.0f - metalness);
    base.f0 = lerp(dielectricF0, metalF0, metalness);
    base.diffuseRoughness = saturate(row.baseDiffuseRoughness);
    base.coatF0 = OpenPBRIorToF0(row.coatIor);
    base.coatDarkening = saturate(row.coatDarkening);
    return base;
}

#endif // MATERIALS_MATERIAL_SURFACE_HLSLI
