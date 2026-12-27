// Regression_slab8_coated_rough_transmission: what a clear coat keeps of the light transmitted through the closure beneath it
// (surfaceLighting.hlsli MaterialsLightingTransmissionTransfer: the path tracer, the image-based light and ray traced subsurface; and
// MaterialsTreeClosureSpecularThrough: raster's background), at the inputs' base roughnesses.
//
// t0: element 0 the base roughnesses (x the smooth one, y the rough one); t1-t3 SlabCore's baked tables.
// u0: float4s: 0 the coat's own transmission toward the view, 1 the transfer over the smooth base, 2 over the rough base, 3 raster's
// through over the smooth base, 4 over the rough base, 5 raster's through of the rough base without a coat, 6 the transfer beneath two
// partial coats, 7 what a tinted coat keeps of the light of a subsurface medium beneath it, 8 the same coat's attenuation of the diffuse
// lobe averaged over cosine-weighted lights; then a scratch pool.

StructuredBuffer<float4> inputs : register(t0);
StructuredBuffer<float2> ggxTable : register(t1);
StructuredBuffer<float> fonTable : register(t2);
StructuredBuffer<float4> fuzzTable : register(t3);
RWStructuredBuffer<uint> results : register(u0);

#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]

#define RESULT_WORDS 36u
#define POOL_WORDS 1024u
#define MATERIALS_RECORD_POOL_LOAD(address) results[RESULT_WORDS + min((address), POOL_WORDS - 1u)]
#define MATERIALS_RECORD_POOL_STORE(address, value) results[RESULT_WORDS + min((address), POOL_WORDS - 1u)] = (value)
#define MATERIALS_FORM_MAX_CLOSURES 3
#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"

#if SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT == 0
#error the generated registered kinds must come first on the include path
#endif

// Clear glass of index 1.5 without a volume: transmission weight 1, colour 1.
MaterialsClosure Glass(float roughness)
{
    MaterialsClosure c = MaterialsDefaultClosure();
    c.diffuseAlbedo = 0.0f.xxx;
    c.f0 = 0.04f.xxx;
    c.f90 = 1.0f.xxx;
    c.roughness = roughness;
    c.weight = 1.0f;
    MaterialsClosureSetExtensionList(c, 1u | (MATERIALS_SPECULAR_TRANSMISSION_EXTENSION_ID << 2u));
    return c;
}

// A smooth clear coat of index 1.5 that absorbs nothing.
MaterialsClosure Coat()
{
    MaterialsClosure c = MaterialsDefaultClosure();
    c.flags = MATERIALS_CLOSURE_MEDIUM;
    c.diffuseAlbedo = 0.0f.xxx;
    c.f0 = 0.04f.xxx;
    c.f90 = 1.0f.xxx;
    c.roughness = 0.0f;
    c.mediumTransmittance = 1.0f.xxx;
    c.mediumDistance = 1.0f;
    c.crossing = 1.0f;
    c.weight = 1.0f;
    return c;
}

void SetTransmission(inout MaterialsTree t, uint closure)
{
    SlabExtensionSpecularTransmission extension;
    uint4 words0;
    uint4 words1;
    extension.Encode(1.0f.xxxx, 0.0f.xxxx, 4u, words0, words1);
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

MaterialsTree Bare(float roughness)
{
    MaterialsTree t = MaterialsTreeFromClosure(Glass(roughness));
    SetTransmission(t, 0u);
    return t;
}

// Layer(coat, glass): closure 0 the coat, over all of closure 1.
MaterialsTree Coated(float roughness)
{
    MaterialsTree t = MaterialsTreeEmpty();
    t.count = 2u;
    t.closures[0] = Coat();
    t.closures[1] = Glass(roughness);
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

// Layer(coat of presence 0.5, Layer(coat of presence 0.75, glass)).
MaterialsTree TwoPartialCoats(float roughness)
{
    MaterialsTree t = MaterialsTreeEmpty();
    t.count = 3u;
    t.closures[0] = Coat();
    t.closures[1] = Coat();
    t.closures[2] = Glass(roughness);
    MaterialsTreeSetSplit(t, 0u, 2u, 0u, true);
    MaterialsTreeSetSplit(t, 1u, 2u, 1u, true);
    t.weight[0] = 0.5f;
    t.weight[1] = 0.75f;
    t.weight[2] = 1.0f;
    t.weight[MaterialsTreeSlot(1u, 2u)] = 1.0f;
    t.weight[MaterialsTreeSlot(0u, 2u)] = 1.0f;
    uint4 words0;
    uint4 words1;
    SlabExtensionSpecularTransmission extension;
    extension.Encode(1.0f.xxxx, 0.0f.xxxx, 4u, words0, words1);
    t.extensionWords[2][0] = words0;
    t.extensionStrength[2][0] = 1.0f;
    return t;
}

// A coat of transmittance 0.5 over a diffuse closure, whose place a subsurface medium takes.
MaterialsTree TintedCoatOverDiffuse()
{
    MaterialsTree t = Coated(0.5f);
    t.closures[0].mediumTransmittance = 0.5f.xxx;
    t.closures[1] = Glass(0.5f);
    t.closures[1].diffuseAlbedo = 0.8f.xxx;
    MaterialsClosureSetExtensionList(t.closures[1], 0u);
    return t;
}

[numthreads(1, 1, 1)]
void CSMain()
{
    const float3 v = MaterialsDefaultClosure().normal; // along the normal every closure has
    const MaterialsTree polished = Coated(inputs[0].x);
    const MaterialsTree rough = Coated(inputs[0].y);
    const MaterialsTree bare = Bare(inputs[0].y);
    const MaterialsLightingSurface litSmooth = MaterialsLightingPrepare(polished, v);
    const MaterialsLightingSurface litRough = MaterialsLightingPrepare(rough, v);
    const MaterialsLightingSurface litBare = MaterialsLightingPrepare(bare, v);
    Store(0u, SlabCoverKindTransmission(MaterialsLeafCover(Coat(), 1.0f), 1.0f));
    Store(1u, MaterialsLightingTransmissionTransfer(litSmooth, 1u));
    Store(2u, MaterialsLightingTransmissionTransfer(litRough, 1u));
    Store(3u, MaterialsTreeClosureSpecularThrough(polished, litSmooth, 1u, v).through);
    Store(4u, MaterialsTreeClosureSpecularThrough(rough, litRough, 1u, v).through);
    Store(5u, MaterialsTreeClosureSpecularThrough(bare, litBare, 0u, v).through);
    Store(6u, MaterialsLightingTransmissionTransfer(MaterialsLightingPrepare(TwoPartialCoats(inputs[0].y), v), 2u));
    const MaterialsLightingSurface medium = MaterialsLightingPrepare(TintedCoatOverDiffuse(), v);
    Store(7u, MaterialsLightingSubsurfaceThrough(medium, 1u));
    float3 lit = 0.0f.xxx;
    [loop]
    for (uint k = 0u; k < 64u; ++k)
    {
        const float mu = sqrt((k + 0.5f) / 64.0f);
        float3 tauL[MATERIALS_LIGHTING_MAX_CLOSURES];
        MaterialsLightingCoverTransmission(medium, float3(sqrt(1.0f - mu * mu), 0.0f, mu), tauL);
        lit += MaterialsLightingTransfer(medium, 1u, tauL).diffuse / 64.0f;
    }
    Store(8u, lit);
}
