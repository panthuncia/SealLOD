#pragma once

#include <DirectXMath.h>

// Glints (docs/material/Slab_Implementation_Plan.md P5b.2): the slab glint variant of the base specular lobe, Kemppinen et al.
// 2025's glinty NDF (ORGMaterials/Slab/SlabGlint.h GlintParameters). Shaders read it as float4(density, microRoughness, filterWidth, 0)
// (PackMaterialGlint).
struct MaterialGlint {
    float density = 1.0e6f;       // candidate facets per unit UV area
    float microRoughness = 0.02f; // alpha*: one facet's lobe width, [1e-3, 1]
    float filterWidth = 1.0f;     // the pixel filter's width in pixels
};

inline DirectX::XMFLOAT4 PackMaterialGlint(const MaterialGlint& g) {
    return { g.density, g.microRoughness, g.filterWidth, 0.0f };
}

inline MaterialGlint UnpackMaterialGlint(const DirectX::XMFLOAT4& v) {
    return { v.x, v.y, v.z };
}

inline constexpr DirectX::XMFLOAT4 kDefaultPackedMaterialGlint = { 1.0e6f, 0.02f, 1.0f, 0.0f };
