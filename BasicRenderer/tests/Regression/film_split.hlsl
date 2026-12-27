// A thin film with no base, lit with what crosses it unscattered apart from its lobe (SLAB_SURFACE_STRAIGHT_THROUGH_APART), as raster's
// blended bucket and the path tracer compile it, for film_split.cpp.
//
// t0: the cases; t1-t3 SlabCore's baked tables. u0: per case four float4s: what goes straight through the film (MaterialsTreeSheetsThrough),
// its lobe times the cosine toward a light behind it, its reflection's body toward one in front, and what goes straight through the film
// under a clear coat (its w: the same of a film in a Layer's top, which passes light by its cover instead); then a scratch pool.
struct FilmCase
{
    uint4 record0;
    uint4 record1;
    float4 surface; // f0, roughness, cosine to the viewer, cosine to the light
};

StructuredBuffer<FilmCase> cases : register(t0);
StructuredBuffer<float2> ggxTable : register(t1);
StructuredBuffer<float> fonTable : register(t2);
StructuredBuffer<float4> fuzzTable : register(t3);
RWStructuredBuffer<uint> results : register(u0);

#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]

#define RESULT_WORDS (16u * CASE_COUNT)
#define POOL_WORDS 1024u
#define MATERIALS_RECORD_POOL_LOAD(address) results[RESULT_WORDS + min((address), POOL_WORDS - 1u)]
#define MATERIALS_RECORD_POOL_STORE(address, value) results[RESULT_WORDS + min((address), POOL_WORDS - 1u)] = (value)
#define MATERIALS_FORM_MAX_CLOSURES 2
#define SLAB_SURFACE_STRAIGHT_THROUGH_APART 1
#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"

#if SLAB_REGISTERED_THIN_SHEET_CLOSURE_KINDS == 0
#error the generated registered kinds must come first on the include path
#endif

MaterialsClosure Film(FilmCase k)
{
    MaterialsClosure c = MaterialsDefaultClosure();
    c.kind = FILM_KIND;
    c.f0 = k.surface.x.xxx;
    c.f90 = 1.0f.xxx;
    c.roughness = k.surface.y;
    c.record = asfloat(k.record0);
#if SLAB_REGISTERED_RECORD_FLOATS > 4
    c.record1 = asfloat(k.record1);
#endif
    c.weight = 1.0f;
    return c;
}

// Layer(a smooth clear coat of index 1.5, film).
MaterialsTree Coated(MaterialsClosure film)
{
    MaterialsClosure coat = MaterialsDefaultClosure();
    coat.flags = MATERIALS_CLOSURE_MEDIUM;
    coat.diffuseAlbedo = 0.0f.xxx;
    coat.roughness = 0.0f;
    coat.crossing = 1.0f;
    coat.weight = 1.0f;
    MaterialsTree t = MaterialsTreeEmpty();
    t.count = 2u;
    t.closures[0] = coat;
    t.closures[1] = film;
    MaterialsTreeSetSplit(t, 0u, 1u, 0u, true);
    t.weight[0] = 1.0f;
    t.weight[1] = 1.0f;
    t.weight[MaterialsTreeSlot(0u, 1u)] = 1.0f;
    return t;
}

void Store(uint index, float4 value)
{
    results[4u * index] = asuint(value.x);
    results[4u * index + 1u] = asuint(value.y);
    results[4u * index + 2u] = asuint(value.z);
    results[4u * index + 3u] = asuint(value.w);
}

[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const FilmCase k = cases[id.x];
    const float muV = k.surface.z;
    const float muL = k.surface.w;
    // The default closure's normal is +z.
    const float3 v = float3(sqrt(1.0f - muV * muV), 0.0f, muV);
    const float3 l = float3(0.0f, sqrt(1.0f - muL * muL), muL);
    const MaterialsClosure film = Film(k);
    MaterialsClosure top = film;
    top.crossing = 1.0f;
    const MaterialsTree tree = MaterialsTreeFromClosure(film);
    const SlabSurfaceClosure closure = MaterialsLightingClosureAt(MaterialsLightingPrepare(tree, v), 0u);
    Store(4u * id.x, float4(MaterialsTreeSheetsThrough(tree, v), 0.0f));
    Store(4u * id.x + 1u, float4(MaterialsLightingClosureTransmission(closure, float3(l.xy, -l.z), v), 0.0f));
    Store(4u * id.x + 2u, float4(MaterialsLightingClosure(closure, l, v).diffuse, 0.0f));
    const float3 inTop = MaterialsTreeSheetsThrough(MaterialsTreeFromClosure(top), v);
    Store(4u * id.x + 3u, float4(MaterialsTreeSheetsThrough(Coated(film), v), max(inTop.x, max(inTop.y, inTop.z))));
}
