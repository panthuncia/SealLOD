#ifndef MATERIALS_OVERLAY_LAYERS_HLSLI
#define MATERIALS_OVERLAY_LAYERS_HLSLI

// The screen overlay (Materials_Overhaul_Plan.md §7, OP7.5; MaterialEvaluation.h Stage::Overlay and Stage::Compose): the per-pixel
// overlay the Overlay stage accumulates program evaluations into (materialOverlayAccumulate.hlsl) and the Compose stage composes
// over the stored surface (materialOverlayCompose.hlsl). One slab per pixel, with its coverage, operator and LayerOver thickness.
//
// The overlay target (MATERIALS_OVERLAY_TARGET, materialOverlayRootConstants.h): a 2D uint4 texture of twice the render extent, a
// 2x2 block of texels per pixel (float bits unless noted):
//   (0, 0)  normal (world, not normalized), coverage
//   (1, 0)  diffuse albedo, roughness
//   (0, 1)  f0, diffuse roughness
//   (1, 1)  f90, operator | f16(thickness) << 16

#include "MaterialsShaders/include/materialOverlayRootConstants.h"
#include "MaterialsShaders/include/materialClosure.hlsli"

struct MaterialsOverlayLayerPixel
{
    MaterialsClosure slab; // a slab closure, its normal as stored (unit, or zero: none)
    float coverage;        // in (0, 1]
    uint op;               // MATERIALS_OVERLAY_MIX_OVER or MATERIALS_OVERLAY_LAYER_OVER (surfaceCompose.hlsli)
    float thickness;       // LayerOver: the top's thickness
};

// The overlay at `pixel`; false where it has none (coverage 0).
bool MaterialsOverlayLayerAt(uint2 pixel, out MaterialsOverlayLayerPixel o)
{
    o = (MaterialsOverlayLayerPixel)0;
    o.slab = MaterialsDefaultClosure();
    Texture2D<uint4> target = ResourceDescriptorHeap[MATERIALS_OVERLAY_TARGET];
    const uint2 b = pixel * 2u;
    const uint4 t00 = target[b];
    if (!(asfloat(t00.w) > 0.0f))
    {
        return false;
    }
    const uint4 t10 = target[b + uint2(1u, 0u)];
    const uint4 t01 = target[b + uint2(0u, 1u)];
    const uint4 t11 = target[b + uint2(1u, 1u)];
    const float3 n = asfloat(t00.xyz);
    o.slab.kind = 0u;
    o.slab.weight = 1.0f;
    o.slab.normal = dot(n, n) > 1.0e-20f ? normalize(n) : 0.0f.xxx;
    o.slab.diffuseAlbedo = asfloat(t10.xyz);
    o.slab.roughness = asfloat(t10.w);
    o.slab.f0 = asfloat(t01.xyz);
    o.slab.diffuseRoughness = asfloat(t01.w);
    o.slab.f90 = asfloat(t11.xyz);
    o.coverage = saturate(asfloat(t00.w));
    o.op = t11.w & 0xFFFFu;
    o.thickness = f16tof32(t11.w >> 16u);
    return true;
}

#endif // MATERIALS_OVERLAY_LAYERS_HLSLI
