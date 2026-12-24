// MaterialsSurfaceGpuTests (OP4 stage 1): the GPU surface files against SlabCore, one mode per compile (MATERIALS_SURFACE_TEST).
// Buffers: t0 cases, t1 aux (pool, ops, directions), t2 second forms, t3 the counts (cases, words in second); t4-t7 the slab
// tables; u0 the output. Root SRVs carry no size (GetDimensions is undefined on them), hence t3.
// A form crosses as FORM_WORDS uints (the layout MaterialsSurfaceGpuTests.cpp writes and reads).

#define MATERIALS_SURFACE_TEST_DECODE 1   // CPU-encoded records: decode, re-encode
#define MATERIALS_SURFACE_TEST_ENCODE 2   // forms: encode
#define MATERIALS_SURFACE_TEST_FIT 3      // forms and op lists: apply
#define MATERIALS_SURFACE_TEST_BLEND 4    // CPU-encoded records, sources and weights: the runtime blend, in place
#define MATERIALS_SURFACE_TEST_LIGHT 5    // CPU-encoded records and directions: decode, prepare, evaluate
#define MATERIALS_SURFACE_TEST_EMISSION 6 // forms and views: N8 emission
#define MATERIALS_SURFACE_TEST_COST 7     // instruction counts only: one decode, prepare and MATERIALS_SURFACE_TEST_LIGHTS lights
#define MATERIALS_SURFACE_TEST_MERGE 8    // one-closure forms (target, source) and a weight: the pending Parameter-mode merge
#define MATERIALS_SURFACE_TEST_SAMPLE 9   // CPU-encoded records and views: the path tracer's sampling (surfaceSampling.hlsli)
#define MATERIALS_SURFACE_TEST_POLICY 10  // overlay ramps (overlayWeights.hlsli) against their CPU twins, and an edge's band test against its weight

StructuredBuffer<uint> cases : register(t0);
StructuredBuffer<uint> aux : register(t1);
StructuredBuffer<uint> second : register(t2);
StructuredBuffer<uint> counts : register(t3);
StructuredBuffer<float2> ggxTable : register(t4);
StructuredBuffer<float> fonTable : register(t5);
StructuredBuffer<float2> averageTable : register(t6);
StructuredBuffer<float4> fuzzTable : register(t7);
RWStructuredBuffer<uint> results : register(u0);
#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]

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
#if MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_BLEND
#define MATERIALS_BLEND_POOL_LOAD(address) results[g_poolBase + (address)]
#define MATERIALS_BLEND_POOL_STORE(address, value) results[g_poolBase + (address)] = (value)
#include "MaterialsShaders/include/surfaceBlend.hlsli"
#endif
#include "MaterialsShaders/include/surfaceLighting.hlsli"
#include "MaterialsShaders/include/surfaceSampling.hlsli"
#include "MaterialsShaders/include/overlayWeights.hlsli"

#define FORM_HEAD 12u // closure count, nodes, root, overlay, coverage, occlusion, emission (3), occupied (3)
#define FORM_NODE 7u
// A closure: kind, flags, weight, crossing, normal (4-6), the parameters (7-24), glint (25-28), record words 0-3 (29-32) and 4-7
// (33-36), the extension list (37: MaterialsClosureExtensionList's word), two extension slots of two units (38-53, slot k's unit u
// at 38 + 8k + 4u) and their strengths (54-55). Units past what the compile holds (MATERIALS_EXTENSION_SLOTS,
// MATERIALS_EXTENSION_SLOT_UNITS) read as zero.
#define FORM_CLOSURE 56u
#define FORM_WORDS (FORM_HEAD + FORM_NODE * MATERIALS_FORM_MAX_NODES + FORM_CLOSURE * MATERIALS_FORM_MAX_CLOSURES)
#define RECORD_CAP 128u // words per record slot in the pools (layout 8 with 32-byte records and two-unit extensions passes 64)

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
    f.occupied = ReadFloat3(b, at + 9u);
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
        c.glintUv = 0.0f.xx;
        c.glintGrad = 0.0f.xxxx;
        c.record = ReadFloat4(b, o + 29u);
#if SLAB_REGISTERED_RECORD_FLOATS > 4
        c.record1 = ReadFloat4(b, o + 33u);
#endif
#if MATERIALS_REGISTERED_EXTENSIONS
        c.extensions = 0u;
        [unroll]
        for (uint k = 0; k < 2u * MATERIALS_EXTENSION_PARAMETER_VECTORS; ++k)
        {
            c.extensionParameters[k] = 0.0f.xxxx;
        }
#endif
        MaterialsClosureSetExtensionList(c, b[o + 37u]);
        f.closures[i] = c;
        [unroll]
        for (uint s = 0; s < MATERIALS_EXTENSION_SLOTS; ++s)
        {
            [unroll]
            for (uint u = 0; u < MATERIALS_EXTENSION_SLOT_UNITS; ++u)
            {
                const uint w = o + 38u + 8u * s + 4u * u;
                f.extensionWords[i][s * MATERIALS_EXTENSION_SLOT_UNITS + u] = uint4(b[w], b[w + 1u], b[w + 2u], b[w + 3u]);
            }
            f.extensionStrength[i][s] = asfloat(b[o + 54u + s]);
        }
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
    Write3(at + 9u, f.occupied);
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
#if SLAB_REGISTERED_RECORD_FLOATS > 4
        Write4(o + 33u, c.record1);
#else
        Write4(o + 33u, 0.0f.xxxx);
#endif
        results[o + 37u] = MaterialsClosureExtensionList(c);
        [unroll]
        for (uint k = 0; k < 18u; ++k)
        {
            results[o + 38u + k] = 0u;
        }
        [unroll]
        for (uint s = 0; s < MATERIALS_EXTENSION_SLOTS; ++s)
        {
            [unroll]
            for (uint u = 0; u < MATERIALS_EXTENSION_SLOT_UNITS; ++u)
            {
                const uint4 words = f.extensionWords[i][s * MATERIALS_EXTENSION_SLOT_UNITS + u];
                const uint w = o + 38u + 8u * s + 4u * u;
                results[w] = words.x;
                results[w + 1u] = words.y;
                results[w + 2u] = words.z;
                results[w + 3u] = words.w;
            }
            results[o + 54u + s] = asuint(f.extensionStrength[i][s]);
        }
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
#if defined(MATERIALS_SURFACE_FIT_STEPS)
    // The plan as a compiler resolves it (SlabFit.h ResolveFitPlan), aux per case: step count, root + 1, node count, the node words
    // (MATERIALS_SURFACE_FIT_NODES), then the steps.
    const uint at = i * (3u + MATERIALS_SURFACE_FIT_NODES + 4u * MATERIALS_SURFACE_FIT_STEPS);
    MaterialsFitState s = MaterialsFitBegin(f);
    const uint count = aux[at];
    [loop]
    for (uint k = 0; k < count; ++k)
    {
        const uint word = at + 3u + MATERIALS_SURFACE_FIT_NODES + 4u * k;
        MaterialsFitApplyStep(s, uint4(aux[word], aux[word + 1u], aux[word + 2u], aux[word + 3u]));
    }
    MaterialsFitEnd(f, s);
    f.root = (int)aux[at + 1u] - 1;
    f.nodeCount = aux[at + 2u];
    [loop]
    for (uint n = 0; n < f.nodeCount; ++n)
    {
        MaterialsFormSetNode(f, n, aux[at + 3u + n]);
    }
#else
    ApplyOps(f, i * 17u);
#endif
    WriteForm(i * FORM_WORDS, f);
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_BLEND
    // second per case: the source's diffuse, F0, roughness, diffuse roughness, normal, and the weight (12 words). Output per case: the
    // stored pixel (a header of 0: it does not blend in place); the pool after every case.
    const uint n = CaseCount();
    if (i >= n)
    {
        return;
    }
    g_poolBase = n * 18u;
    [loop]
    for (uint k = 0; k < RECORD_CAP; ++k)
    {
        const uint address = MaterialsRecordAddress(cases[i * 18u + 17u], k);
        results[g_poolBase + address] = aux[address];
    }
    const uint header = cases[i * 18u];
    MaterialsBlendLobe source;
    source.diffuse = ReadFloat3(second, i * 12u);
    source.f0 = ReadFloat3(second, i * 12u + 3u);
    source.roughness = asfloat(second[i * 12u + 6u]);
    const float sigma = asfloat(second[i * 12u + 7u]);
    const float3 normal = ReadFloat3(second, i * 12u + 8u);
    const float w = asfloat(second[i * 12u + 11u]);
    MaterialsEncodedSurface e;
    e.header = MaterialsBlendsInPlace(header, cases[i * 18u + 17u]) ? header : 0u;
    e.baseColorOpacity = ReadFloat4(cases, i * 18u + 1u);
    e.normalRoughness = ReadFloat4(cases, i * 18u + 5u);
    e.specularAo = ReadFloat4(cases, i * 18u + 9u);
    e.emissive = ReadFloat4(cases, i * 18u + 13u);
    e.recordWords = cases[i * 18u + 17u]; // the record's offset, as ReadStored takes it
    if (e.header != 0u)
    {
        MaterialsBlendGuides(e.baseColorOpacity, e.normalRoughness, e.specularAo, e.emissive, source, normal, float4(0.0f.xxx, sigma), 1.0f, 1.0f, w);
        MaterialsBlendRecord(header, e.recordWords, source, sigma, normal, w);
    }
    WriteEncoded(i * 18u, e);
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
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_SAMPLE
    // One thread per (case, view, chunk), case-major: second holds the views as float4. A chunk takes every
    // MATERIALS_SURFACE_TEST_CHUNKS-th sample and quadrature direction, so WARP spreads a case over its cores. Per thread, 12
    // words (4, 5 and 11 unused), summed over a case's chunks by the test (reciprocity is the lighting mode's, run both ways):
    //   0-2   the sum of f cos / pdf over the chunk's samples of Sample (MATERIALS_SURFACE_TEST_SAMPLES per case and view)
    //   3     the sum of its luminance's squares, for the estimate's variance
    //   6-8   the chunk's part of the quadrature of f cos over the sphere (MATERIALS_SURFACE_TEST_QUADRATURE Fibonacci directions)
    //   9     the same for the pdf
    //   10    quadrature directions where f cos > 0 but the pdf is 0 (support the sampler misses)
    const uint views = SecondWords() / 4u;
    if (i >= CaseCount()) // counts[0] is the thread count: cases times views times chunks
    {
        return;
    }
    const uint chunk = i % MATERIALS_SURFACE_TEST_CHUNKS;
    const uint pair = i / MATERIALS_SURFACE_TEST_CHUNKS;
    const uint c = pair / views;
    const float3 v = normalize(ReadFloat3(second, (pair % views) * 4u));
    const MaterialsTree tree = ReadStoredTree(c * 18u);
    const MaterialsLightingSurface s = MaterialsLightingPrepare(tree, v);
    const MaterialsSamplingLobes lobes = MaterialsSamplingPrepare(s, v);
    float3 sampled = 0.0f.xxx;
    float squares = 0.0f;
    float3 quadrature = 0.0f.xxx;
    float pdfIntegral = 0.0f;
    uint missed = 0u;
    const float solidAngle = 4.0f * 3.14159265f / float(MATERIALS_SURFACE_TEST_QUADRATURE);
    uint state = i * 747796405u + 2891336453u;
    // The chunk's samples, then its quadrature directions, through one loop: one call site for the evaluation and the pdf
    // (WARP's JIT fails a shader that inlines them twice beside the sampler; the device is removed or the output is zero).
    const uint samples = (MATERIALS_SURFACE_TEST_SAMPLES - chunk + MATERIALS_SURFACE_TEST_CHUNKS - 1u) / MATERIALS_SURFACE_TEST_CHUNKS;
    const uint directions = (MATERIALS_SURFACE_TEST_QUADRATURE - chunk + MATERIALS_SURFACE_TEST_CHUNKS - 1u) / MATERIALS_SURFACE_TEST_CHUNKS;
    [loop]
    for (uint t = 0; t < samples + directions; ++t)
    {
        const bool sample = t < samples;
        float3 l;
        if (sample)
        {
            float3 u;
            [unroll]
            for (uint d = 0; d < 3; ++d)
            {
                state = state * 747796405u + 2891336453u;
                uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
                word = (word >> 22u) ^ word;
                u[d] = min(float(word >> 8u) * (1.0f / 16777216.0f), 0.99999994f);
            }
            if (!MaterialsSamplingSample(s, lobes, v, u, l))
            {
                continue;
            }
        }
        else
        {
            const uint q = chunk + (t - samples) * MATERIALS_SURFACE_TEST_CHUNKS;
            const float z = 1.0f - (2.0f * float(q) + 1.0f) / float(MATERIALS_SURFACE_TEST_QUADRATURE);
            const float phi = 2.39996323f * float(q);
            const float r = sqrt(max(1.0f - z * z, 0.0f));
            l = float3(r * cos(phi), r * sin(phi), z);
        }
        const SlabSurfaceResponse f = MaterialsLightingEvaluate(s, l, v);
        const float3 fc = f.diffuse + f.specular;
        const float pdf = MaterialsSamplingPdf(s, lobes, l, v);
        if (sample)
        {
            if (pdf > 0.0f)
            {
                const float3 w = fc / pdf;
                sampled += w;
                const float y = dot(w, float3(0.2126f, 0.7152f, 0.0722f));
                squares += y * y;
            }
        }
        else
        {
            quadrature += fc * solidAngle;
            pdfIntegral += pdf * solidAngle;
            missed += any(fc > 1e-6f) && !(pdf > 0.0f) ? 1u : 0u;
        }
    }
    Write3(i * 12u, sampled);
    Write3(i * 12u + 3u, float3(squares, 0.0f, 0.0f));
    Write3(i * 12u + 6u, quadrature);
    results[i * 12u + 9u] = asuint(pdfIntegral);
    results[i * 12u + 10u] = missed;
#elif MATERIALS_SURFACE_TEST == MATERIALS_SURFACE_TEST_POLICY
    // cases per case: mode, then (weight, offset, band, relief), distance, the source's normal, the view, the edge (noise, wavelength, flatten,
    // relief) and the sample's normal and position (22 words). results per case: the ramp's weight, the edge's, the edge's band test.
    if (i >= CaseCount())
    {
        return;
    }
    const uint at = i * 22u;
    const uint mode = cases[at];
    const float3 params = ReadFloat3(cases, at + 1u);
    const float distance = asfloat(cases[at + 5u]);
    const float3 normal = ReadFloat3(cases, at + 6u);
    MaterialsOverlayQuery q = (MaterialsOverlayQuery)0;
    q.viewWS = ReadFloat3(cases, at + 9u);
    q.normalWS = ReadFloat3(cases, at + 16u);
    q.positionWS = ReadFloat3(cases, at + 19u);
    q.relief = asfloat(cases[at + 4u]);
    MaterialsOverlayEdge edge;
    edge.noise = asfloat(cases[at + 12u]);
    edge.wavelength = asfloat(cases[at + 13u]);
    edge.flatten = asfloat(cases[at + 14u]);
    edge.relief = asfloat(cases[at + 15u]);
    results[3u * i] = asuint(MaterialsOverlayRampWeight(mode, params, MaterialsOverlayRampDistance(mode, distance, normal, q.viewWS)));
    results[3u * i + 1u] = asuint(MaterialsOverlayEdgeBlend(q, mode, params, edge, distance, normal).weight);
    q.normalWS = q.viewWS; // the band test has no normal and no relief
    q.relief = 0.0f;
    q.bound = true;
    results[3u * i + 2u] = asuint(MaterialsOverlayEdgeBlend(q, mode, params, edge, distance, normal).weight);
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
