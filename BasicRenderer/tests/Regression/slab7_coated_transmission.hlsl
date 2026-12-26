// Regression_slab7_coated_transmission: what raster's forward bucket passes of the background through a specular transmission
// (surfaceLighting.hlsli MaterialsTreeSpecularThrough and MaterialsTreeClosureSpecularThrough, called by clodHostShade.hlsli), and what the
// same closure's transmission lobe keeps toward the view (MaterialsLightingTransmissionTransfer, which the path tracer and
// the deferred image-based light apply).
//
// t0: element 0 the coat's transmittance at normal incidence (rgb), 1 the transmission colour (rgb), 2 the view (xyz).
// u0: float4s: 0 the bare glass through, 1 the coated glass through, 2 the coated glass' transfer, 3 the coated glass' single closure
// query (what the thick, refracted path multiplies), then a scratch pool.

StructuredBuffer<float4> inputs : register(t0);
RWStructuredBuffer<uint> results : register(u0);

#define SLAB_TABLE_GGX(i) (0.0f).xx
#define SLAB_TABLE_FON(i) (0.0f)
#define SLAB_TABLE_FUZZ(i) (0.0f).xxxx

#define RESULT_WORDS 16u
#define POOL_WORDS 1024u
#define MATERIALS_RECORD_POOL_LOAD(address) results[RESULT_WORDS + min((address), POOL_WORDS - 1u)]
#define MATERIALS_RECORD_POOL_STORE(address, value) results[RESULT_WORDS + min((address), POOL_WORDS - 1u)] = (value)
#define MATERIALS_FORM_MAX_CLOSURES 2
#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"

#if SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT == 0
#error the generated registered kinds must come first on the include path
#endif

// Interfaces that reflect nothing (F0 = F90 = 0): the tables have no part in the result, and the coat's cover is its medium alone.
MaterialsClosure Glass()
{
    MaterialsClosure c = MaterialsDefaultClosure();
    c.diffuseAlbedo = 0.0f.xxx;
    c.f0 = 0.0f.xxx;
    c.f90 = 0.0f.xxx;
    c.roughness = 0.1f;
    c.weight = 1.0f;
    MaterialsClosureSetExtensionList(c, 1u | (MATERIALS_SPECULAR_TRANSMISSION_EXTENSION_ID << 2u));
    return c;
}

void SetTransmission(inout MaterialsTree t, uint closure)
{
    SlabExtensionSpecularTransmission extension;
    uint4 words0;
    uint4 words1;
    extension.Encode(float4(1.0f, inputs[1].rgb), 0.0f.xxxx, 4u, words0, words1);
    if (closure == 0u)
    {
        t.extensionWords[0][0] = words0;
        t.extensionStrength[0][0] = 1.0f;
    }
    else
    {
        t.extensionWords[1][0] = words0;
        t.extensionStrength[1][0] = 1.0f;
    }
}

MaterialsTree Bare()
{
    MaterialsTree t = MaterialsTreeFromClosure(Glass());
    SetTransmission(t, 0u);
    return t;
}

// Layer(coat, glass): closure 0 the coat, a medium in the Layer's top, over all of closure 1.
MaterialsTree Coated()
{
    MaterialsTree t = MaterialsTreeEmpty();
    MaterialsClosure coat = MaterialsDefaultClosure();
    coat.flags = MATERIALS_CLOSURE_MEDIUM;
    coat.diffuseAlbedo = 0.0f.xxx;
    coat.f0 = 0.0f.xxx;
    coat.f90 = 0.0f.xxx;
    coat.roughness = 0.1f;
    coat.mediumTransmittance = inputs[0].rgb;
    coat.mediumDistance = 1.0f;
    coat.crossing = 1.0f;
    coat.weight = 1.0f;
    t.count = 2u;
    t.closures[0] = coat;
    t.closures[1] = Glass();
    MaterialsTreeSetSplit(t, 0u, 1u, 0u, true);
    t.weight[0] = 1.0f;
    t.weight[1] = 1.0f;
    t.weight[MaterialsTreeSlot(0u, 1u)] = 1.0f;
    SetTransmission(t, 1u);
    return t;
}

void Store(uint index, float3 value)
{
    results[4u * index] = asuint(value.x);
    results[4u * index + 1u] = asuint(value.y);
    results[4u * index + 2u] = asuint(value.z);
    results[4u * index + 3u] = 0u;
}

[numthreads(1, 1, 1)]
void CSMain()
{
    const float3 v = normalize(inputs[2].xyz);
    const MaterialsTree coated = Coated();
    Store(0u, MaterialsTreeSpecularThrough(Bare(), v));
    Store(1u, MaterialsTreeSpecularThrough(coated, v));
    const MaterialsLightingSurface lit = MaterialsLightingPrepare(coated, v);
    Store(2u, MaterialsLightingTransmissionTransfer(lit, 1u));
    Store(3u, MaterialsTreeClosureSpecularThrough(coated, lit, 1u, v).through);
}
