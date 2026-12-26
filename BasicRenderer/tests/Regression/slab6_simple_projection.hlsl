// Regression_slab6_simple_projection: the module's encoder (surfaceRecord.hlsli MaterialsEncodeTree) with and without room for the
// pixel's record, as materialEvaluate.hlsl calls it. Without, it stores the tree's simple projection.
//
// t0: element 0 the base's diffuse albedo (rgb) and roughness, 1 the base's F0 (rgb), 2 the coat's transmittance (rgb) and roughness.
// u0: 18 words an encoding (the four guide targets as floats, the header, the record's words), then a pool of POOL_WORDS words an encoding.
//   encoding 0: the base alone (a simple pixel). 1: the coat over the base, whole. 2: the coat over the base, without a record.

StructuredBuffer<float4> inputs : register(t0);
RWStructuredBuffer<uint> results : register(u0);

#define SLAB_TABLE_GGX(i) (0.0f).xx
#define SLAB_TABLE_FON(i) (0.0f)
#define SLAB_TABLE_FUZZ(i) (0.0f).xxxx

#define ENCODINGS 3u
#define ENCODING_WORDS 18u
#define POOL_WORDS 1024u // a record at offset 0: word k at 32 k, at most 32 words
static uint g_pool = 0u;
#define MATERIALS_RECORD_POOL_LOAD(address) results[g_pool + min((address), POOL_WORDS - 1u)]
#define MATERIALS_RECORD_POOL_STORE(address, value) results[g_pool + min((address), POOL_WORDS - 1u)] = (value)
#include "MaterialsShaders/include/surfaceRecord.hlsli"

MaterialsClosure Base()
{
    MaterialsClosure c = MaterialsDefaultClosure();
    c.diffuseAlbedo = inputs[0].rgb;
    c.roughness = inputs[0].w;
    c.f0 = inputs[1].rgb;
    c.f90 = MaterialsF90FromF0(c.f0);
    c.normal = float3(0.0f, 0.0f, 1.0f);
    c.weight = 1.0f;
    return c;
}

// The normal form of Layer(coat, base): closure 0 the coat, a medium slab (no diffuse lobe), in the Layer's top.
MaterialsTree Coated()
{
    MaterialsTree t = MaterialsTreeEmpty();
    MaterialsClosure coat = MaterialsDefaultClosure();
    coat.flags = MATERIALS_CLOSURE_MEDIUM;
    coat.diffuseAlbedo = 0.0f.xxx;
    coat.mediumTransmittance = inputs[2].rgb;
    coat.mediumDistance = 1.0f;
    coat.crossing = 1.0f;
    coat.roughness = inputs[2].w;
    coat.f0 = 0.04f.xxx;
    coat.f90 = 1.0f.xxx;
    coat.weight = 1.0f;
    t.count = 2u;
    t.closures[0] = coat;
    t.closures[1] = Base();
    MaterialsTreeSetSplit(t, 0u, 1u, 0u, true);
    t.weight[0] = 1.0f;
    t.weight[1] = 1.0f;
    t.weight[MaterialsTreeSlot(0u, 1u)] = 1.0f;
    return t;
}

void Encode(uint index, MaterialsTree t, bool hasRecord)
{
    g_pool = ENCODING_WORDS * ENCODINGS + POOL_WORDS * index;
    const MaterialsEncodedSurface e = MaterialsEncodeTree(t, 0u, hasRecord);
    const float4 guides[4] = { e.baseColorOpacity, e.normalRoughness, e.specularAo, e.emissive };
    [unroll]
    for (uint g = 0u; g < 4u; ++g)
    {
        [unroll]
        for (uint k = 0u; k < 4u; ++k)
        {
            results[ENCODING_WORDS * index + 4u * g + k] = asuint(guides[g][k]);
        }
    }
    results[ENCODING_WORDS * index + 16u] = e.header;
    results[ENCODING_WORDS * index + 17u] = e.recordWords;
}

[numthreads(1, 1, 1)]
void CSMain()
{
    Encode(0u, MaterialsTreeFromClosure(Base()), true);
    Encode(1u, Coated(), true);
    Encode(2u, Coated(), false);
}
