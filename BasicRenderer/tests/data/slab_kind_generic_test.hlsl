// SlabKindGenericGpuTests: every kind's HLSL through the generated dispatch (slabKinds.hlsli, then the registered kinds'
// MaterialsKinds/slabRegisteredKinds.hlsli for ids 16 and up) for one case. Layout mirrors KindCase in SlabKindGenericGpuTests.cpp.

StructuredBuffer<float2> ggxTable : register(t1);
StructuredBuffer<float> fonTable : register(t2);
StructuredBuffer<float2> averageTable : register(t3);
StructuredBuffer<float4> fuzzTable : register(t4);
// The dielectric's (E_R, E_T) texels.
StructuredBuffer<float2> dielectricTable : register(t5);
#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_AVERAGE(i) averageTable[i]
#define SLAB_TABLE_DIELECTRIC(i) dielectricTable[i]

#include "MaterialsShaders/include/slabSurface.hlsli"

struct KindCase
{
    uint4 header;        // category (0 closure, 1 cover, 2 extension modulation, 3 registered closure from a Slab base,
                         // 4 extension words, 5 a closure's cover role, 6 a Fresnel, Frame or Interior extension), kind, lobe; 3, 4: parameter count; 4: registered (z)
    float4 p0;
    float4 p1;
    float4 p2;
    float4 l;            // closure: the light; extension: the half vector h; w: the extension's alpha
    float4 v;            // closure: the view; w: a cover's mu
    float4 u;            // the sample point (xy); categories 3, 4: the parameters 0-3
    float4 u1;           // categories 3, 4: the parameters 4-7
    float4 belowDiffuse; // a cover's interreflection inputs; 5: the transmittance T(1)
    float4 belowSpecular; // w: a cover's spread, belowSpread / belowSpecular
    uint4 words0;        // 4: the CPU Encode's words 0-3 (PayloadOf reads them); 3: the CPU record's words 0-3
    uint4 words1;        // 4: words 4-7; 3: the record's words 4-7
    float4 normalWeight; // 3, 5: the base's normal and weight; 5: the cover's weight in w
    int4 cover;          // 3: the base's cover; 5: (parent, 0, 0, 0)
    float4 base0;        // 5: the closure's base Slab payload
    float4 base1;
    float4 base2;
    float4 coverage;     // 5: the cover's coverage (x)
};

#include "slab_gpu_test_count.hlsli"
StructuredBuffer<KindCase> cases : register(t0);
RWStructuredBuffer<float4> results : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint count = SLAB_GPU_TEST_CASE_COUNT(KindCase);
    if (id.x >= count)
    {
        return;
    }
    const KindCase k = cases[id.x];
    const uint base = id.x * 10u;
    [unroll]
    for (uint i = 0; i < 10u; ++i)
    {
        results[base + i] = 0.0f.xxxx;
    }
    if (k.header.x == 0u)
    {
        SlabSurfaceClosure c;
        c.kind = k.header.y;
        c.p0 = k.p0;
        c.p1 = k.p1;
        c.p2 = k.p2;
        c.normal = float3(0.0f, 0.0f, 1.0f);
        c.weight = 1.0f;
        c.cover = SLAB_SURFACE_NO_COVER;
        const uint lobe = k.header.z;
        const float3 l = k.l.xyz;
        const float3 v = k.v.xyz;
        const SlabSurfaceResponse f = SlabClosureKindEvaluateLocal(c, l, v);
        const SlabSurfaceResponse a = SlabClosureKindAlbedo(c, v.z);
        const SlabSurfaceResponse avg = SlabClosureKindAverageAlbedo(c);
        const SlabClosureShape shape = SlabClosureKindShape(c);
        const float3 sampled = SlabClosureKindSampleLocal(c, v, k.u.xy, lobe);
        results[base + 0] = float4(f.diffuse, SlabClosureKindLobeEligible(c, 0u) ? 1.0f : 0.0f);
        results[base + 1] = float4(f.specular, SlabClosureKindLobeEligible(c, 1u) ? 1.0f : 0.0f);
        results[base + 2] = float4(a.diffuse, SlabClosureKindGuideInverseEss(c, v.z));
        results[base + 3] = float4(a.specular, shape.roughness);
        results[base + 4] = float4(avg.diffuse, SlabClosureKindPdfLocal(c, l, v, lobe));
        results[base + 5] = float4(avg.specular, 0.0f);
        results[base + 6] = float4(sampled, SlabClosureKindPdfLocal(c, sampled, v, lobe));
        results[base + 7] = float4(shape.diffuseColor, 0.0f);
        results[base + 8] = float4(shape.specularColor, 0.0f);
    }
    else if (k.header.x == 1u)
    {
        SlabSurfaceCover c = (SlabSurfaceCover)0;
        c.kind = k.header.y;
        c.p0 = k.p0;
        c.p1 = k.p1;
        c.p2 = k.p2;
        c.normal = float3(0.0f, 0.0f, 1.0f);
        c.coverage = 1.0f;
        c.weight = 1.0f;
        c.parent = SLAB_SURFACE_NO_COVER;
        const SlabCoverScale g = SlabCoverKindInterreflection(c, k.belowDiffuse.xyz, k.belowSpecular.xyz, k.belowSpecular.xyz * k.belowSpecular.w);
        results[base + 0] = float4(SlabCoverKindTransmission(c, k.v.w), 0.0f);
        results[base + 1] = float4(g.diffuse, 0.0f);
        results[base + 2] = float4(g.specular, 0.0f);
        results[base + 3] = float4(g.emission, 0.0f);
        results[base + 4] = float4(SlabCoverKindMeanRoundTrip(c), SlabCoverKindRoughness(c));
        results[base + 5] = float4(SlabCoverKindMeanTransmission(c), 0.0f);
    }
    else if (k.header.x == 2u)
    {
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        e.kind = k.header.y;
        e.p0 = k.p0;
        e.p1 = k.p1;
        e.p2 = k.p2;
        e.closure = 0u;
        e.strength = 1.0f;
        results[base + 0] = float4(SlabExtensionKindModulation(e, k.l.w, k.l.xyz, SlabMakeFrame(float3(0.0f, 0.0f, 1.0f))), 0.0f, 0.0f, 0.0f);
    }
    else if (k.header.x == 3u)
    {
        SlabSurfaceClosure b;
        b.kind = SLAB_CLOSURE_KIND_SLAB;
        b.p0 = k.p0;
        b.p1 = k.p1;
        b.p2 = k.p2;
        b.normal = k.normalWeight.xyz;
        b.weight = k.normalWeight.w;
        b.cover = k.cover.x;
        // The record round trip: the kind's GPU EncodeRecord of the parameters, then FromBase with that record.
        uint4 record0, record1;
        SlabRegisteredClosureKindEncodeRecord(k.header.y, k.u, k.u1, k.header.z, record0, record1);
        const SlabSurfaceClosure c = SlabRegisteredClosureKindFromBase(k.header.y, b, record0, record1);
        results[base + 0] = c.p0;
        results[base + 1] = c.p1;
        results[base + 2] = c.p2;
        results[base + 3] = float4(c.normal, c.weight);
        results[base + 4] = float4(float(c.kind), float(c.cover), 0.0f, 0.0f);
        results[base + 5] = asfloat(record0);
        results[base + 6] = asfloat(record1);
    }
    else if (k.header.x == 4u)
    {
        // An extension's stored words: PayloadOf of the CPU's words, and (a registered kind) its GPU Encode of the parameters.
        const SlabSurfaceExtension e = SlabExtensionKindPayloadOf(k.header.y, k.words0, k.words1);
        results[base + 0] = e.p0;
        results[base + 1] = e.p1;
        results[base + 2] = e.p2;
        results[base + 3] = float4(float(SlabExtensionKindUnits(k.header.y)), 0.0f, 0.0f, 0.0f);
        if (k.header.w != 0u)
        {
            uint4 words0, words1;
            SlabRegisteredExtensionKindEncode(k.header.y, k.u, k.u1, k.header.z, words0, words1);
            results[base + 4] = asfloat(words0);
            results[base + 5] = asfloat(words1);
        }
    }
    else if (k.header.x == 6u)
    {
        // A Fresnel or Frame extension (header.z its interface): the factor at (f0 u, f90 u1, cos v.w), or the turned frame and
        // the modulation at (alpha l.w, l, v); then Bake at strength coverage.x of the Slab closure base0-2.
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        e.kind = k.header.y;
        e.p0 = k.p0;
        e.p1 = k.p1;
        e.p2 = k.p2;
        e.strength = 1.0f;
#if SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
        if (k.header.z == SLAB_EXTENSION_INTERFACE_INTERIOR)
        {
            // An Interior extension (OP10.4): its medium.
            const SlabSurfaceInterior m = SlabExtensionKindInterior(e);
            results[base + 0] = float4(m.sigmaA, m.g);
            results[base + 1] = float4(m.sigmaS, m.thinWalled ? 1.0f : 0.0f);
            return;
        }
#endif
        if (k.header.z == SLAB_EXTENSION_INTERFACE_FRESNEL)
        {
            results[base + 0] = float4(SlabExtensionKindFresnelFactor(e, k.u.xyz, k.u1.xyz, k.v.w), 0.0f);
        }
        else
        {
            SlabFrame frame;
            frame.t = k.belowDiffuse.xyz;
            frame.b = k.belowSpecular.xyz;
            frame.n = k.normalWeight.xyz;
            const SlabFrame turned = SlabExtensionKindTangentFrame(e, frame);
            results[base + 0] = float4(turned.t, SlabExtensionKindFrameModulation(e, k.l.w, k.l.xyz, k.v.xyz));
            results[base + 1] = float4(turned.b, 0.0f);
            results[base + 2] = float4(turned.n, 0.0f);
        }
        SlabSurfaceClosure c = (SlabSurfaceClosure)0;
        c.kind = SLAB_CLOSURE_KIND_SLAB;
        c.p0 = k.base0;
        c.p1 = k.base1;
        c.p2 = k.base2;
        const SlabSurfaceClosure baked = SlabExtensionKindBake(e, k.coverage.x, c);
        results[base + 4] = baked.p0;
        results[base + 5] = baked.p1;
        results[base + 6] = baked.p2;
    }
    else
    {
        // A closure's cover role, as surfaceKinds.hlsli MaterialsLeafCover picks it: the Fuzz kind's fuzz cover, a registered
        // kind's own (SlabRegisteredClosureKindMakeCover), else a Dielectric cover of the base's interface and T(1).
        SlabSurfaceClosure c;
        c.kind = k.header.y;
        c.p0 = k.p0;
        c.p1 = k.p1;
        c.p2 = k.p2;
        c.normal = k.normalWeight.xyz;
        c.weight = 1.0f;
        c.cover = SLAB_SURFACE_NO_COVER;
        SlabSurfaceClosure b = c;
        b.kind = SLAB_CLOSURE_KIND_SLAB;
        b.p0 = k.base0;
        b.p1 = k.base1;
        b.p2 = k.base2;
        const float3 transmittance = k.belowDiffuse.xyz;
        const float coverage = k.coverage.x;
        const float weight = k.normalWeight.w;
        const int parent = k.cover.x;
        SlabSurfaceCover cover;
        if (c.kind == SLAB_CLOSURE_KIND_FUZZ)
        {
            cover = SlabMakeFuzzCover(c.p0.xyz, c.p0.w, c.normal, coverage, weight, parent);
        }
        else if (!SlabRegisteredClosureKindMakeCover(c.kind, c, transmittance, coverage, weight, parent, cover))
        {
            cover = SlabMakeDielectricCover(transmittance, b.p0.w, b.p1.xyz, b.p2.xyz, b.normal, coverage, weight, 1.0f);
            cover.parent = parent;
        }
        results[base + 0] = cover.p0;
        results[base + 1] = cover.p1;
        results[base + 2] = cover.p2;
        results[base + 3] = float4(cover.normal, cover.coverage);
        results[base + 4] = float4(cover.weight, float(cover.parent), float(cover.kind), 0.0f);
    }
}
