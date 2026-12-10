// MaterialsSurfaceGpuTests (OP4 stage 1): the GPU surface files against SlabCore, one mode per compile (MATERIALS_SURFACE_TEST).
// Buffers: t0 cases, t1 aux (pool, ops, directions), t2 second forms, t3 the counts (cases, words in second); t4-t7 the slab
// tables; u0 the output. Root SRVs carry no size (GetDimensions is undefined on them), hence t3.
// A form crosses as FORM_WORDS uints (the layout MaterialsSurfaceGpuTests.cpp writes and reads).

#define MATERIALS_SURFACE_TEST_DECODE 1   // CPU-encoded records: decode, re-encode
#define MATERIALS_SURFACE_TEST_ENCODE 2   // forms: encode
#define MATERIALS_SURFACE_TEST_FIT 3      // forms and op lists: apply
#define MATERIALS_SURFACE_TEST_COMPOSE 4  // program and source forms, operator, weight, plans: compose, fit
#define MATERIALS_SURFACE_TEST_LIGHT 5    // CPU-encoded records and directions: decode, prepare, evaluate
#define MATERIALS_SURFACE_TEST_EMISSION 6 // forms and views: N8 emission
#define MATERIALS_SURFACE_TEST_COST 7     // instruction counts only: one decode, prepare and MATERIALS_SURFACE_TEST_LIGHTS lights
#define MATERIALS_SURFACE_TEST_MERGE 8    // one-closure forms (target, source) and a weight: the pending Parameter-mode merge

StructuredBuffer<uint> cases : register(t0);
StructuredBuffer<uint> aux : register(t1);
StructuredBuffer<uint> second : register(t2);
StructuredBuffer<uint> counts : register(t3);
StructuredBuffer<float2> ggxTable : register(t4);
StructuredBuffer<float> fonTable : register(t5);
StructuredBuffer<float4> averageTable : register(t6);
StructuredBuffer<float4> fuzzTable : register(t7);
RWStructuredBuffer<uint> results : register(u0);
#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_AVERAGE(i) averageTable[i]

// MATERIALS_SURFACE_FIT_TRACE_CASE: the fit's trace values (MATERIALS_FIT_TRACE, surfaceFit.hlsli) of that case, after the
// forms: a count, then the values.
#if defined(MATERIALS_SURFACE_FIT_TRACE_CASE)
static bool g_fitTrace = false;
static uint g_fitTraceCount = 0u;
void MaterialsSurfaceTestTrace(float value)
{
    if (g_fitTrace && g_fitTraceCount + 1u < MATERIALS_SURFACE_FIT_TRACE_WORDS)
    {
        results[MATERIALS_SURFACE_FIT_TRACE_BASE + 1u + g_fitTraceCount] = asuint(value);
        ++g_fitTraceCount;
        results[MATERIALS_SURFACE_FIT_TRACE_BASE] = g_fitTraceCount;
    }
}
#define MATERIALS_FIT_TRACE(value) MaterialsSurfaceTestTrace(value)
#endif

// The pool: the decoder reads aux, the encoder writes the output's pool region.
static uint g_poolBase = 0u;
#define MATERIALS_RECORD_POOL_LOAD(address) aux[(address)]
#define MATERIALS_RECORD_POOL_STORE(address, value) results[g_poolBase + (address)] = (value)

#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/surfaceFit.hlsli"
#include "MaterialsShaders/include/surfaceCompose.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"

#define FORM_HEAD 9u
#define FORM_NODE 7u
#define FORM_CLOSURE 38u
#define FORM_WORDS (FORM_HEAD + FORM_NODE * MATERIALS_FORM_MAX_NODES + FORM_CLOSURE * MATERIALS_FORM_MAX_CLOSURES)
#define RECORD_CAP 64u // words per record slot in the pools

float3 ReadFloat3(StructuredBuffer<uint> b, uint at) { return asfloat(uint3(b[at], b[at + 1u], b[at + 2u])); }
float4 ReadFloat4(StructuredBuffer<uint> b, uint at) { return asfloat(uint4(b[at], b[at + 1u], b[at + 2u], b[at + 3u])); }

MaterialsForm ReadForm(StructuredBuffer<uint> b, uint at)
{
    MaterialsForm f = MaterialsFormEmpty();
    f.closureCount = b[at];
    f.nodeCount = b[at + 1u];
    f.root = asint(b[at + 2u]);
    f.overlay = (b[at + 3u] & 1u) != 0u;
    f.coverage = asfloat(b[at + 4u]);
    f.occlusion = asfloat(b[at + 5u]);
    f.emission = ReadFloat3(b, at + 6u);
    [unroll]
    for (uint n = 0; n < MATERIALS_FORM_MAX_NODES; ++n)
    {
        const uint o = at + FORM_HEAD + FORM_NODE * n;
        f.parent[n] = asint(b[o]);
        f.side[n] = b[o + 1u];
        f.child0[n] = asint(b[o + 2u]);
        f.child1[n] = asint(b[o + 3u]);
        f.weight[n] = asfloat(b[o + 4u]);
        f.kind[n] = asint(b[o + 5u]);
        f.alive[n] = b[o + 6u] != 0u;
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_FORM_MAX_CLOSURES; ++i)
    {
        const uint o = at + FORM_HEAD + FORM_NODE * MATERIALS_FORM_MAX_NODES + FORM_CLOSURE * i;
        MaterialsClosure c;
        c.kind = b[o];
        c.flags = b[o + 1u];
        c.weight = asfloat(b[o + 2u]);
        c.crossing = asfloat(b[o + 3u]);
        c.normal = ReadFloat3(b, o + 4u);
        c.diffuseAlbedo = ReadFloat3(b, o + 7u);
        c.f0 = ReadFloat3(b, o + 10u);
        c.f90 = ReadFloat3(b, o + 13u);
        c.roughness = asfloat(b[o + 16u]);
        c.diffuseRoughness = asfloat(b[o + 17u]);
        c.emission = ReadFloat3(b, o + 18u);
        c.mediumTransmittance = ReadFloat3(b, o + 21u);
        c.mediumDistance = asfloat(b[o + 24u]);
        c.glint = ReadFloat4(b, o + 25u);
        c.record = ReadFloat4(b, o + 29u);
        f.closures[i] = c;
        f.glintWords[i] = uint4(b[o + 33u], b[o + 34u], b[o + 35u], b[o + 36u]);
        f.glintStrength[i] = asfloat(b[o + 37u]);
    }
    return f;
}

void Write3(uint at, float3 v)
{
    results[at] = asuint(v.x);
    results[at + 1u] = asuint(v.y);
    results[at + 2u] = asuint(v.z);
}
void Write4(uint at, float4 v)
{
    Write3(at, v.xyz);
    results[at + 3u] = asuint(v.w);
}

void WriteForm(uint at, MaterialsForm f)
{
    results[at] = f.closureCount;
    results[at + 1u] = f.nodeCount;
    results[at + 2u] = asuint(f.root);
    results[at + 3u] = f.overlay ? 1u : 0u;
    results[at + 4u] = asuint(f.coverage);
    results[at + 5u] = asuint(f.occlusion);
    Write3(at + 6u, f.emission);
    [unroll]
    for (uint n = 0; n < MATERIALS_FORM_MAX_NODES; ++n)
    {
        const uint o = at + FORM_HEAD + FORM_NODE * n;
        results[o] = asuint(f.parent[n]);
        results[o + 1u] = f.side[n];
        results[o + 2u] = asuint(f.child0[n]);
        results[o + 3u] = asuint(f.child1[n]);
        results[o + 4u] = asuint(f.weight[n]);
        results[o + 5u] = asuint(f.kind[n]);
        results[o + 6u] = f.alive[n] ? 1u : 0u;
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_FORM_MAX_CLOSURES; ++i)
    {
        const uint o = at + FORM_HEAD + FORM_NODE * MATERIALS_FORM_MAX_NODES + FORM_CLOSURE * i;
        const MaterialsClosure c = f.closures[i];
        results[o] = c.kind;
        results[o + 1u] = c.flags;
        results[o + 2u] = asuint(c.weight);
        results[o + 3u] = asuint(c.crossing);
        Write3(o + 4u, c.normal);
        Write3(o + 7u, c.diffuseAlbedo);
        Write3(o + 10u, c.f0);
        Write3(o + 13u, c.f90);
        results[o + 16u] = asuint(c.roughness);
        results[o + 17u] = asuint(c.diffuseRoughness);
        Write3(o + 18u, c.emission);
        Write3(o + 21u, c.mediumTransmittance);
        results[o + 24u] = asuint(c.mediumDistance);
        Write4(o + 25u, c.glint);
        Write4(o + 29u, c.record);
        results[o + 33u] = f.glintWords[i].x;
        results[o + 34u] = f.glintWords[i].y;
        results[o + 35u] = f.glintWords[i].z;
        results[o + 36u] = f.glintWords[i].w;
        results[o + 37u] = asuint(f.glintStrength[i]);
    }
}

// Encoded pixel: header, 16 guide floats, record words (18 words).
void WriteEncoded(uint at, MaterialsEncodedSurface e)
{
    results[at] = e.header;
    Write4(at + 1u, e.baseColorOpacity);
    Write4(at + 5u, e.normalRoughness);
    Write4(at + 9u, e.specularAo);
    Write4(at + 13u, e.emissive);
    results[at + 17u] = e.recordWords;
}

// A stored pixel as a case: header, 16 guide floats (as the targets return them), the record's offset in aux (18 words).
MaterialsForm ReadStored(uint at)
{
    return MaterialsDecodeSurface(cases[at], ReadFloat4(cases, at + 1u), ReadFloat4(cases, at + 5u), ReadFloat4(cases, at + 9u), ReadFloat4(cases, at + 13u),
        cases[at + 17u]);
}

// The same stored pixel as the canonical tree lighting takes.
MaterialsTree ReadStoredTree(uint at)
{
    return MaterialsDecodeTree(cases[at], ReadFloat4(cases, at + 1u), ReadFloat4(cases, at + 5u), ReadFloat4(cases, at + 9u), ReadFloat4(cases, at + 13u),
        cases[at + 17u]);
}

void ApplyOps(inout MaterialsForm f, uint at)
{
    const uint count = aux[at];
    [loop]
    for (uint k = 0; k < count; ++k)
    {
        MaterialsFitApplyOp(f, aux[at + 1u + k]);
    }
}

uint CaseCount() { return counts[0]; }
uint SecondWords() { return counts[1]; }

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
#if MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_DECODE
    // Output per case: the decoded form, then the re-encoded pixel; the pool after every case.
    const uint n = CaseCount();
    if (i >= n)
    {
        return;
    }
    const MaterialsForm f = ReadStored(i * 18u);
    const uint stride = FORM_WORDS + 18u;
    WriteForm(i * stride, f);
    g_poolBase = n * stride;
#ifndef BISECT_SKIP
    WriteEncoded(i * stride + FORM_WORDS, MaterialsEncodeSurface(f, MaterialsRecordOffset(0u, i, RECORD_CAP)));
#endif
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_ENCODE
    const uint n = CaseCount();
    if (i >= n)
    {
        return;
    }
    g_poolBase = n * 18u;
    WriteEncoded(i * 18u, MaterialsEncodeSurface(ReadForm(cases, i * FORM_WORDS), MaterialsRecordOffset(0u, i, RECORD_CAP)));
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_FIT
    // aux per case: op count, 16 ops.
    if (i >= CaseCount())
    {
        return;
    }
    MaterialsForm f = ReadForm(cases, i * FORM_WORDS);
#if defined(MATERIALS_SURFACE_FIT_TRACE_CASE)
    g_fitTrace = i == MATERIALS_SURFACE_FIT_TRACE_CASE;
#endif
    ApplyOps(f, i * 17u);
    WriteForm(i * FORM_WORDS, f);
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_COMPOSE
    // cases: program forms; second: source forms; aux per case: operator, weight, thickness, then the program's plan (count,
    // 16 ops), then the overlay plan (count, 16 ops). The kernel's order: compose (endpoints branch), fit.
    if (i >= CaseCount())
    {
        return;
    }
    const MaterialsForm program = ReadForm(cases, i * FORM_WORDS);
    const MaterialsForm source = ReadForm(second, i * FORM_WORDS);
    const uint at = i * 37u;
    const uint op = aux[at];
    const float weight = asfloat(aux[at + 1u]);
    const float thickness = asfloat(aux[at + 2u]);
    // One fit call site: the plan is chosen by the branch (inlining ApplyOps per branch doubles the shader; WARP's JIT time
    // follows its size).
    MaterialsForm f;
    uint plan = at + 3u;
    const uint endpoint = MaterialsComposeEndpoint(op, weight, program, source);
    if (endpoint == MATERIALS_COMPOSE_PROGRAM)
    {
        f = program;
    }
    else if (endpoint == MATERIALS_COMPOSE_SOURCE)
    {
        f = source;
        plan = ~0u;
    }
    else
    {
        f = MaterialsComposeOverlay(program, source, op, weight, thickness);
        plan = at + 20u;
    }
    if (plan != ~0u)
    {
        ApplyOps(f, plan);
    }
    WriteForm(i * FORM_WORDS, f);
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_LIGHT
    // aux: the pool; second: direction pairs (L, V) as float4 pairs, shared by every case. Output per case and pair: f cos
    // diffuse, specular (6 words).
    const uint n = CaseCount();
    if (i >= n)
    {
        return;
    }
    const uint pairs = SecondWords() / 8u;
    const MaterialsTree f = ReadStoredTree(i * 18u);
    [loop]
    for (uint p = 0; p < pairs; ++p)
    {
        const float3 l = ReadFloat3(second, p * 8u);
        const float3 v = ReadFloat3(second, p * 8u + 4u);
        const MaterialsLightingSurface s = MaterialsLightingPrepare(f, v);
        const SlabSurfaceResponse r = MaterialsLightingEvaluate(s, l, v);
        Write3((i * pairs + p) * 6u, r.diffuse);
        Write3((i * pairs + p) * 6u + 3u, r.specular);
    }
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_EMISSION
    // second: views as float4; one thread per (case, view), the count of those pairs; output per pair: the emission by node id,
    // or with MATERIALS_SURFACE_TEST_EMISSION_TREE by the canonical tree (meaningful for pruned forms of at most 4 closures).
    // Two dispatches: one shader holding both runs past WARP's time limit, each alone takes seconds.
    if (i >= CaseCount())
    {
        return;
    }
    const uint views = SecondWords() / 4u;
    const MaterialsForm f = ReadForm(cases, (i / views) * FORM_WORDS);
    const float3 v = ReadFloat3(second, (i % views) * 4u);
#ifdef MATERIALS_SURFACE_TEST_EMISSION_TREE
    Write3(i * 3u, MaterialsTreeEmissionAt(MaterialsTreeFromForm(f), v));
#else
    Write3(i * 3u, MaterialsFormEmissionAt(f, v));
#endif
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_MERGE
    // cases: target forms; second: source forms (closure 0 of each); aux: the weight per case. Output: the target form.
    if (i >= CaseCount())
    {
        return;
    }
    MaterialsForm f = ReadForm(cases, i * FORM_WORDS);
    const MaterialsForm source = ReadForm(second, i * FORM_WORDS);
    MaterialsFitPendingMerge(f.closures[0], source.closures[0], asfloat(aux[i]));
    WriteForm(i * FORM_WORDS, f);
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_COST
    const float3 v = normalize(ReadFloat3(second, 4u));
    SlabSurfaceResponse sum = (SlabSurfaceResponse)0;
#if MATERIALS_SURFACE_TEST_SIMPLE
    const SlabSurfaceClosure c = MaterialsSimpleClosure(ReadFloat4(cases, 1u), ReadFloat4(cases, 5u), ReadFloat4(cases, 9u), ReadFloat4(cases, 13u));
    [unroll]
    for (uint p = 0; p < MATERIALS_SURFACE_TEST_LIGHTS; ++p)
    {
        const SlabSurfaceResponse r = MaterialsLightingSimple(c, normalize(ReadFloat3(second, 8u * p)), v);
        sum.diffuse += r.diffuse;
        sum.specular += r.specular;
    }
#else
    const MaterialsLightingSurface s = MaterialsLightingPrepare(ReadStoredTree(0u), v);
    [unroll]
    for (uint p = 0; p < MATERIALS_SURFACE_TEST_LIGHTS; ++p)
    {
        const SlabSurfaceResponse r = MaterialsLightingEvaluate(s, normalize(ReadFloat3(second, 8u * p)), v);
        sum.diffuse += r.diffuse;
        sum.specular += r.specular;
    }
#endif
    Write3(i * 6u, sum.diffuse);
    Write3(i * 6u + 3u, sum.specular);
#endif
}
