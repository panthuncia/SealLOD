#ifndef MATERIALS_SURFACE_KINDS_HLSLI
#define MATERIALS_SURFACE_KINDS_HLSLI

// A normal-form closure as the kinds see it (slabKinds.hlsli): its BSDF as a SlabSurfaceClosure and its interface as a
// SlabSurfaceCover (SlabNormalForm.cpp KindClosureOf, LeafCover). surfaceFit.hlsli and surfaceLighting.hlsli share them.
// The includer defines the table loaders (slabTables.hlsli).

#include "MaterialsShaders/include/materialClosure.hlsli"
#include "MaterialsShaders/include/slabSurface.hlsli"

SlabSurfaceClosure MaterialsKindClosure(MaterialsClosure c, float weight)
{
    if (c.kind == 1u)
    {
        return SlabMakeFuzzClosure(saturate(c.diffuseAlbedo), saturate(c.roughness), c.normal, weight, SLAB_SURFACE_NO_COVER);
    }
    const SlabSurfaceClosure base = SlabMakeSlabClosure(c.diffuseAlbedo, c.roughness, c.f0, c.diffuseRoughness, c.f90, c.normal, weight,
        SLAB_SURFACE_NO_COVER);
    if (c.kind == 0u)
    {
        return base;
    }
#if SLAB_REGISTERED_RECORD_WORDS > 4
    const uint4 record1 = asuint(c.record1);
#else
    const uint4 record1 = uint4(0u, 0u, 0u, 0u);
#endif
    return SlabRegisteredClosureKindFromBase(c.kind, base, asuint(c.record), record1);
}

// One-way normal-incidence transmittance of the closure's medium over its crossing; 0 without a medium.
float3 MaterialsCoverTransmittance(MaterialsClosure c)
{
    if ((c.flags & MATERIALS_CLOSURE_MEDIUM) == 0u)
    {
        return 0.0f.xxx;
    }
    return c.crossing <= 0.0f ? 1.0f.xxx : pow(saturate(c.mediumTransmittance), c.crossing / max(c.mediumDistance, 1.0e-12f));
}

// The closure's interface as a cover, present (SlabNormalForm.cpp LeafCover; SlabKinds.h ClosureKindModel::MakeCover): a fuzz
// is a fuzz cover; a registered kind with its own cover role makes its cover (SlabRegisteredClosureKindMakeCover); anything
// else a dielectric cover of its specular interface, its medium's transmittance (an opaque closure transmits nothing).
SlabSurfaceCover MaterialsLeafCover(MaterialsClosure c, float weight)
{
    if (c.kind == 1u)
    {
        return SlabMakeFuzzCover(saturate(c.diffuseAlbedo), saturate(c.roughness), c.normal, 1.0f, weight, SLAB_SURFACE_NO_COVER);
    }
#if SLAB_REGISTERED_CLOSURE_KIND_COUNT > 0
    if (MaterialsKindIsRegisteredClosure(c.kind))
    {
        SlabSurfaceCover own;
        if (SlabRegisteredClosureKindMakeCover(c.kind, MaterialsKindClosure(c, 1.0f), MaterialsCoverTransmittance(c), 1.0f, weight,
                SLAB_SURFACE_NO_COVER, own))
        {
            return own;
        }
    }
#endif
    return SlabMakeDielectricCover(MaterialsCoverTransmittance(c), c.roughness, c.f0, c.f90, c.normal, 1.0f, weight, 1.0f);
}

// One-way normal-incidence transmittance of a leaf given it is present (SlabFit.cpp LeafTransmittanceOf): its cover role's, a
// Dielectric cover's media and any other cover kind's tau(1). Without a registered kind of its own cover role it is
// MaterialsLeafTransmittance, which materialClosure.hlsli defines it as.
#if SLAB_REGISTERED_COVER_CLOSURE_KIND_COUNT > 0
float3 MaterialsKindLeafTransmittance(MaterialsClosure c)
{
    if (MaterialsKindIsRegisteredClosure(c.kind))
    {
        const SlabSurfaceCover cover = MaterialsLeafCover(c, 1.0f);
        if (cover.kind != SLAB_COVER_KIND_DIELECTRIC)
        {
            return SlabCoverKindTransmission(cover, 1.0f);
        }
    }
    return MaterialsLeafTransmittance(c);
}
#endif

#endif // MATERIALS_SURFACE_KINDS_HLSLI
