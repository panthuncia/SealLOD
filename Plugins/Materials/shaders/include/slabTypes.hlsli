#ifndef SLAB_TYPES_HLSLI
#define SLAB_TYPES_HLSLI

// The single-slab path (docs/material/Slab_Implementation_Plan.md P1.4). A slab pixel's V1 surface already holds the slab's
// parameters: BaseColorOpacity.rgb its diffuse albedo, SpecularAo.rgb its RGB F0, square-root encoded (MaterialWriteSurfaceSample, BF-21), F90 1. It is
// marked in its surface record and identity by SURFACE_FLAG_SLAB, so lighting builds its base layer from those values
// (ApplySlabBaseLayer, utilities.hlsli) instead of rebuilding a dielectric from the material's OpenPBR row.

// SARP_SURFACE_FLAG_SLAB (include/SARP/RenderModule/Surface.h): the low 16 flag bits also travel in identity.y[31:16].
#define SURFACE_FLAG_SLAB (1u << 14u)
// SARP_SURFACE_PAYLOAD_SLAB_CLOSURE: Payload0/1 hold slab closure 1 (slabStorage.hlsli), as the slab header says.
#define SURFACE_PAYLOAD_SLAB_CLOSURE 5u

// The index of refraction whose normal-incidence Fresnel is f0, (1 + sqrt f0) / (1 - sqrt f0): the inverse of
// OpenPBRIorToF0. The base layer's diffuse energy tables are indexed by IOR; a slab gives them its mean F0. Metals' F0 maps
// past the tables' range, where they clamp, but a metal slab has no diffuse to scale.
float SlabF0ToIor(float f0)
{
    const float s = sqrt(saturate(f0));
    return (1.0f + s) / max(1.0f - s, 1.0e-3f);
}

#endif // SLAB_TYPES_HLSLI
