#ifndef SLAB_STORAGE_HLSLI
#define SLAB_STORAGE_HLSLI

// Deferred storage of a slab surface (docs/material/Slab_Implementation_Plan.md P3.5). The CPU twin is
// SlabCore/include/SlabCore/SlabStorage.h, which documents the layout; SlabGpuTests checks the two agree.
//
// Builtin::Surface::SlabHeader (R32_UInt) holds the header; 0 (the visibility clear) is background: every surface writer
// writes one (layout 5, P5b.3). Closure 0 is the V1 surface. Closure 1, when the header counts two, is a cover. Layout 2 (decision D6): the V1
// NormalRoughness of a covered pixel is the top visible interface, the cover's, so every V1 reader (SSR, denoisers, AO,
// DLSS-RR guides) sees the surface the eye does; the base's normal and roughness move to Payload1:
//   NormalRoughness = (cover normal, cover perceptual roughness)
//   Payload0 = (T(1).rgb, coverage)
//   Payload1 = (cover F0, base perceptual roughness, octahedral base normal)
// Layout 3 adds the fuzz layer (header bit 17), the outermost cover, in Builtin::Surface::SlabFuzz (R32G32_UInt):
//   x = sqrt(color) as three 10-bit unorms, y = (weight, fuzz roughness) as 10-bit unorms
// It lies on the top interface beneath it (the cover's normal, else the base's). Layout 4 adds the glint bit (18): closure 0's
// specular carries the Glint distribution variant, its context in Builtin::Surface::SlabGlint (R32G32B32A32_UInt,
// slabGlint.hlsli SlabEncodeGlint). Layout 5 adds the domain bit (19): a contributor with its own BSDF wrote the pixel and
// lights it itself; closure count 0, and generic lighting skips it (SlabHeaderIsDomain). Layout 6 (P5b.5) adds the extension
// kind (bits 20-24): closure 0 is the registered closure kind it names (ids 16-31), built as a Slab closure and turned into it
// with the 16-byte record in materials.surface.slab-ext (R32G32B32A32_UInt; SlabExtensionClosureFromBase). SlabStorage.h has
// the rest.

#include "MaterialsShaders/include/slabTemplateIds.hlsli"
#include "MaterialsShaders/include/slabGlint.hlsli"

#define SLAB_STORAGE_LAYOUT_VERSION 6u

struct SlabStorageHeader
{
    uint layoutVersion;
    uint closureCount;
    uint programTemplate;
    uint tier;
    uint basisCount;
    bool multipleNormals;
    bool coloredTransmission;
    bool fuzz;
    bool glint;
    bool written;
    bool domain;
    uint extensionKind; // a registered closure kind's id (16-31), 0 for none (layout 6)
};

uint SlabEncodeHeader(SlabStorageHeader h)
{
    return (h.layoutVersion & 0xFu) | ((h.closureCount & 0x7u) << 4) | ((h.programTemplate & 0x7u) << 7) | ((h.tier & 0x3u) << 10)
        | ((h.basisCount & 0x7u) << 12) | (h.multipleNormals ? (1u << 15) : 0u) | (h.coloredTransmission ? (1u << 16) : 0u)
        | (h.fuzz ? (1u << 17) : 0u) | (h.glint ? (1u << 18) : 0u) | (h.domain ? (1u << 19) : 0u) | ((h.extensionKind & 0x1Fu) << 20)
        | (h.written ? (1u << 31) : 0u);
}

SlabStorageHeader SlabDecodeHeader(uint bits)
{
    SlabStorageHeader h;
    h.layoutVersion = bits & 0xFu;
    h.closureCount = (bits >> 4) & 0x7u;
    h.programTemplate = (bits >> 7) & 0x7u;
    h.tier = (bits >> 10) & 0x3u;
    h.basisCount = (bits >> 12) & 0x7u;
    h.multipleNormals = ((bits >> 15) & 1u) != 0;
    h.coloredTransmission = ((bits >> 16) & 1u) != 0;
    h.fuzz = ((bits >> 17) & 1u) != 0;
    h.glint = ((bits >> 18) & 1u) != 0;
    h.domain = ((bits >> 19) & 1u) != 0;
    h.extensionKind = (bits >> 20) & 0x1Fu;
    h.written = ((bits >> 31) & 1u) != 0;
    return h;
}

// Whether a slab pixel stores a coat: the cover in the payloads (SlabEncodeCover), NormalRoughness the cover's (layout 2, D6).
// Its closures are the base, the coat's reflection when coated, and the fuzz's sheen when the fuzz bit is set, so a coat is
// counted beyond the base and the sheen. A legacy pixel (layout 0) has none.
bool SlabHeaderHasCoat(SlabStorageHeader h)
{
    return h.layoutVersion == SLAB_STORAGE_LAYOUT_VERSION && h.closureCount >= (h.fuzz ? 3u : 2u);
}

// Layout 6 only (the renderer reads layout 7 through surfaceHeader.hlsli): whether layout 6's one-closure class could not shade the pixel: it stores
// more than one closure, a distribution variant (the glint, layout 4) or an extension kind (layout 6), which that class compiles
// out.
bool SlabHeaderIsComplex(SlabStorageHeader h)
{
    return h.layoutVersion == SLAB_STORAGE_LAYOUT_VERSION && (h.closureCount >= 2u || h.glint || h.extensionKind != 0u);
}

// Whether a contributor's domain BSDF owns the pixel (layout 5): generic lighting skips it. SlabStorage.h SlabHeaderIsDomain.
bool SlabHeaderIsDomain(SlabStorageHeader h)
{
    return h.layoutVersion == SLAB_STORAGE_LAYOUT_VERSION && h.domain;
}

// A header for a pixel whose closures are all in storage; layoutVersion and written are set.
SlabStorageHeader SlabMakeHeader(uint closureCount, uint programTemplate, uint tier)
{
    SlabStorageHeader h;
    h.layoutVersion = SLAB_STORAGE_LAYOUT_VERSION;
    h.closureCount = closureCount;
    h.programTemplate = programTemplate;
    h.tier = tier;
    h.basisCount = 1u;
    h.multipleNormals = false;
    h.coloredTransmission = false;
    h.fuzz = false;
    h.glint = false;
    h.written = true;
    h.domain = false;
    h.extensionKind = 0u;
    return h;
}

// A domain pixel's header (layout 5): no closures, the domain bit and written.
SlabStorageHeader SlabMakeDomainHeader()
{
    SlabStorageHeader h = SlabMakeHeader(0u, 0u, 0u);
    h.basisCount = 0u;
    h.domain = true;
    return h;
}

float2 SlabSignNotZero(float2 v)
{
    return float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
}

float2 SlabOctEncode(float3 n)
{
    float2 e = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0f)
    {
        e = (1.0f - abs(e.yx)) * SlabSignNotZero(e);
    }
    return e;
}

float3 SlabOctDecode(float2 e)
{
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    const float t = saturate(-n.z);
    n.x += n.x >= 0.0f ? -t : t;
    n.y += n.y >= 0.0f ? -t : t;
    return normalize(n);
}

// A covered pixel's cover, and the base interface's normal and roughness that its storage moves out of NormalRoughness.
struct SlabStoredCover
{
    float3 transmittance; // T(1)
    float coverage;
    float f0;
    float roughness;      // perceptual, the cover's
    float3 normal;        // unit, world space, the cover's
    float baseRoughness;  // perceptual, closure 0's
    float3 baseNormal;    // unit, world space, closure 0's
};

void SlabEncodeCover(SlabStoredCover c, out float4 normalRoughness, out float4 payload0, out float4 payload1)
{
    normalRoughness = float4(normalize(c.normal), saturate(c.roughness));
    payload0 = float4(saturate(c.transmittance), saturate(c.coverage));
    payload1 = float4(saturate(c.f0), saturate(c.baseRoughness), SlabOctEncode(c.baseNormal));
}

SlabStoredCover SlabDecodeCover(float4 normalRoughness, float4 payload0, float4 payload1)
{
    SlabStoredCover c;
    c.transmittance = payload0.rgb;
    c.coverage = payload0.a;
    c.f0 = payload1.x;
    c.roughness = normalRoughness.w;
    c.normal = normalize(normalRoughness.xyz);
    c.baseRoughness = payload1.y;
    c.baseNormal = SlabOctDecode(payload1.zw);
    return c;
}

// The fuzz layer's record (layout 3; SlabCore StoredFuzz).
struct SlabStoredFuzz
{
    float3 color;
    float weight;
    float roughness;
};

uint SlabUnorm10(float v)
{
    return uint(round(saturate(v) * 1023.0f));
}

uint2 SlabEncodeFuzz(SlabStoredFuzz fuzz)
{
    const float3 c = sqrt(saturate(fuzz.color));
    return uint2(SlabUnorm10(c.r) | (SlabUnorm10(c.g) << 10) | (SlabUnorm10(c.b) << 20), SlabUnorm10(fuzz.weight) | (SlabUnorm10(fuzz.roughness) << 10));
}

SlabStoredFuzz SlabDecodeFuzz(uint2 bits)
{
    SlabStoredFuzz fuzz;
    const float3 c = float3(bits.x & 1023u, (bits.x >> 10) & 1023u, (bits.x >> 20) & 1023u) / 1023.0f;
    fuzz.color = c * c;
    fuzz.weight = float(bits.y & 1023u) / 1023.0f;
    fuzz.roughness = float((bits.y >> 10) & 1023u) / 1023.0f;
    return fuzz;
}

#endif // SLAB_STORAGE_HLSLI
