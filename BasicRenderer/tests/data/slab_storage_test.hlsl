// SlabGpuTests: slabStorage.hlsli against ORGMaterials/Slab/SlabStorage.h. Layouts mirror StorageCase and StorageResult in
// SlabGpuTests.cpp. The payload halves go through f32tof16, as a store to an RGBA16F target would.
#include "MaterialsShaders/include/slabStorage.hlsli"
#include "MaterialsShaders/include/slabGlint.hlsli"

struct StorageCase
{
    float4 transmittanceCoverage;
    float4 f0Roughness;   // f0, base roughness, unused, unused
    float4 normal;        // xyz, the base normal (Payload1)
    uint4 fields;         // closureCount, programTemplate, tier, basisCount
    uint4 flags;          // multipleNormals, coloredTransmission, written, fuzz
    float4 fuzzColorWeight;
    float4 fuzzRoughness; // x; y: the domain flag (layout 5); z: the extension kind (layout 6)
    float4 glintParameters; // density, microRoughness, filterWidth, glint flag
    float4 glintUv;         // uv, dUVdx
    float4 glintDUVdy;      // dUVdy
};

struct StorageResult
{
    uint4 halves;         // Payload0.xy, Payload0.zw, Payload1.xy, Payload1.zw, low half first
    uint header;
    uint headerRoundTrip; // 1 when decode(encode(h)) == h
    uint2 fuzz;           // SlabEncodeFuzz
    float4 decodedNormal; // the normal decoded from the stored halves
    uint4 glint;          // SlabEncodeGlint(SlabGlintPrepare(...))
    uint4 glintRoundTrip; // SlabEncodeGlint(SlabDecodeGlint(glint))
};

#include "slab_gpu_test_count.hlsli"
StructuredBuffer<StorageCase> cases : register(t0);
RWStructuredBuffer<StorageResult> results : register(u0);

uint PackHalves(float a, float b)
{
    return f32tof16(a) | (f32tof16(b) << 16);
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint count = SLAB_GPU_TEST_CASE_COUNT(StorageCase);
    if (id.x >= count)
    {
        return;
    }
    const StorageCase c = cases[id.x];

    SlabStorageHeader h = SlabMakeHeader(c.fields.x, c.fields.y, c.fields.z);
    h.basisCount = c.fields.w;
    h.multipleNormals = c.flags.x != 0;
    h.coloredTransmission = c.flags.y != 0;
    h.written = c.flags.z != 0;
    h.fuzz = c.flags.w != 0;
    h.glint = c.glintParameters.w != 0.0f;
    h.domain = c.fuzzRoughness.y != 0.0f;
    h.extensionKind = uint(c.fuzzRoughness.z);
    const uint bits = SlabEncodeHeader(h);
    const SlabStorageHeader d = SlabDecodeHeader(bits);
    const bool same = d.layoutVersion == h.layoutVersion && d.closureCount == h.closureCount && d.programTemplate == h.programTemplate
        && d.tier == h.tier && d.basisCount == h.basisCount && d.multipleNormals == h.multipleNormals
        && d.coloredTransmission == h.coloredTransmission && d.fuzz == h.fuzz && d.glint == h.glint && d.written == h.written && d.domain == h.domain
        && d.extensionKind == h.extensionKind;

    SlabStoredCover cover;
    cover.transmittance = c.transmittanceCoverage.rgb;
    cover.coverage = c.transmittanceCoverage.a;
    cover.f0 = c.f0Roughness.x;
    cover.roughness = 0.5f;
    cover.normal = float3(0.0f, 0.0f, 1.0f);
    cover.baseRoughness = c.f0Roughness.y;
    cover.baseNormal = c.normal.xyz;
    float4 normalRoughness;
    float4 payload0;
    float4 payload1;
    SlabEncodeCover(cover, normalRoughness, payload0, payload1);

    StorageResult r;
    r.halves = uint4(PackHalves(payload0.x, payload0.y), PackHalves(payload0.z, payload0.w), PackHalves(payload1.x, payload1.y),
        PackHalves(payload1.z, payload1.w));
    r.header = bits;
    r.headerRoundTrip = same ? 1u : 0u;
    SlabStoredFuzz fuzz;
    fuzz.color = c.fuzzColorWeight.rgb;
    fuzz.weight = c.fuzzColorWeight.a;
    fuzz.roughness = c.fuzzRoughness.x;
    r.fuzz = SlabEncodeFuzz(fuzz);
    const float4 stored0 = f16tof32(uint4(r.halves.x, r.halves.x >> 16, r.halves.y, r.halves.y >> 16));
    const float4 stored1 = f16tof32(uint4(r.halves.z, r.halves.z >> 16, r.halves.w, r.halves.w >> 16));
    r.decodedNormal = float4(SlabDecodeCover(normalRoughness, stored0, stored1).baseNormal, 0.0f);
    SlabGlintParameters glint;
    glint.density = c.glintParameters.x;
    glint.microRoughness = c.glintParameters.y;
    glint.filterWidth = c.glintParameters.z;
    r.glint = SlabEncodeGlint(SlabGlintPrepare(glint, c.glintUv.xy, c.glintUv.zw, c.glintDUVdy.xy));
    r.glintRoundTrip = SlabEncodeGlint(SlabDecodeGlint(r.glint));
    results[id.x] = r;
}
