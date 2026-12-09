#ifndef MATERIALS_SURFACE_RECORD_HLSLI
#define MATERIALS_SURFACE_RECORD_HLSLI

// Storage layout 7 on the GPU (docs/material/Materials_Storage_Layout.md, the normative text; Materials_Surface_Gpu.md §3):
// the twin of SlabCore's SlabRecord.cpp, bit for bit. A covered pixel is:
//   - the guide targets: BaseColorOpacity (unorm8: diffuse, coverage), NormalRoughness (half: basis 0, roughness), SpecularAo
//     (unorm8: sqrt F0, occlusion), Emissive (half: emission, EON sigma). The encoder returns them as floats; the targets
//     quantize. The decoder takes them as the targets return them.
//   - the header (R32_UInt);
//   - a record in the per-frame pool, complex pixels only. Word k of the record whose offset target holds O is at pool word
//     O + 32 k (MaterialsRecordOffset). The includer defines the pool's accessors:
//         MATERIALS_RECORD_POOL_STORE(address, value)   (encoder)
//         MATERIALS_RECORD_POOL_LOAD(address)           (decoder; a uint)
//
// The form the encoder takes is fitted (at most 4 closures, 3 extra normals) and carries its folded emission
// (MaterialsFormFoldEmission). Closures of zero weight are pruned first. The decoder returns the canonical form: closures and
// splits in preorder, weights relative to the root's, every closure's normal from its basis.

#include "MaterialsShaders/include/surfaceForm.hlsli"

#define MATERIALS_RECORD_LAYOUT_VERSION 7u
#define MATERIALS_RECORD_MAX_CLOSURES 4u
#define MATERIALS_RECORD_MAX_EXTRA_BASES 3u
#define MATERIALS_RECORD_BLOCK 32u
#define MATERIALS_RECORD_SLAB_WORDS 4u
#define MATERIALS_RECORD_FUZZ_WORDS 2u
#define MATERIALS_RECORD_REGISTERED_WORDS 8u
#define MATERIALS_RECORD_GLINT_WORDS 4u
// The closures a decoded form can hold: layout 7's 4, or fewer where the includer sizes the form for a lighting class.
#if MATERIALS_FORM_MAX_CLOSURES < 4
#define MATERIALS_RECORD_FORM_CLOSURES MATERIALS_FORM_MAX_CLOSURES
#else
#define MATERIALS_RECORD_FORM_CLOSURES 4
#endif

// Header bits (§3).
#define MATERIALS_HEADER_SIMPLE (1u << 12)
#define MATERIALS_HEADER_DOMAIN (1u << 13)
#define MATERIALS_HEADER_OVERLAY (1u << 14)
#define MATERIALS_HEADER_STATE_SUM (1u << 15)
#define MATERIALS_HEADER_SLAB (1u << 16)
#define MATERIALS_HEADER_FUZZ (1u << 17)
#define MATERIALS_HEADER_REGISTERED (1u << 18)
#define MATERIALS_HEADER_GLINT (1u << 19)
#define MATERIALS_HEADER_DIELECTRIC_COVER (1u << 20)
#define MATERIALS_HEADER_FUZZ_COVER (1u << 21)
#define MATERIALS_HEADER_OPAQUE_COVER (1u << 22)
#define MATERIALS_HEADER_WRITTEN (1u << 31)

// Lighting classes (plan §6.3; SlabRecord.h LightingClass).
#define MATERIALS_LIGHTING_BACKGROUND 0u
#define MATERIALS_LIGHTING_DOMAIN 1u
#define MATERIALS_LIGHTING_SIMPLE 2u
#define MATERIALS_LIGHTING_SMALL 3u
#define MATERIALS_LIGHTING_GENERAL 4u

uint MaterialsHeaderVersion(uint h) { return h & 0xfu; }
uint MaterialsHeaderClosures(uint h) { return (h >> 4) & 0x7u; }
uint MaterialsHeaderCovers(uint h) { return (h >> 7) & 0x7u; }
uint MaterialsHeaderExtraBases(uint h) { return (h >> 10) & 0x3u; }

uint MaterialsClassifyHeader(uint h)
{
    if (h == 0u)
    {
        return MATERIALS_LIGHTING_BACKGROUND;
    }
    if ((h & MATERIALS_HEADER_DOMAIN) != 0u)
    {
        return MATERIALS_LIGHTING_DOMAIN;
    }
    if ((h & MATERIALS_HEADER_SIMPLE) != 0u)
    {
        return MATERIALS_LIGHTING_SIMPLE;
    }
    if (MaterialsHeaderClosures(h) <= 2u && MaterialsHeaderCovers(h) <= 1u && (h & MATERIALS_HEADER_REGISTERED) == 0u && MaterialsHeaderExtraBases(h) <= 1u)
    {
        return MATERIALS_LIGHTING_SMALL;
    }
    return MATERIALS_LIGHTING_GENERAL;
}

// The offset target's value for record `indexInBin` of a bin of `recordWords`-word records starting at pool word `binBaseWord`
// (a multiple of 32), and the pool address of a record's word k.
uint MaterialsRecordOffset(uint binBaseWord, uint indexInBin, uint recordWords)
{
    return binBaseWord + (indexInBin & ~(MATERIALS_RECORD_BLOCK - 1u)) * recordWords + (indexInBin & (MATERIALS_RECORD_BLOCK - 1u));
}
uint MaterialsRecordAddress(uint offset, uint word) { return offset + MATERIALS_RECORD_BLOCK * word; }

// --- Encodings (§4, §5) -----------------------------------------------------------------------------------------------------

uint MaterialsUnorm(float v, uint bits) { return (uint)floor(saturate(v) * (float)((1u << bits) - 1u) + 0.5f); }
float MaterialsFromUnorm(uint q, uint bits) { return (float)(q & ((1u << bits) - 1u)) / (float)((1u << bits) - 1u); }

uint MaterialsPackRgb10(float3 c, bool sqrtSpace)
{
    const float3 v = sqrtSpace ? sqrt(saturate(c)) : c;
    return MaterialsUnorm(v.x, 10u) | (MaterialsUnorm(v.y, 10u) << 10) | (MaterialsUnorm(v.z, 10u) << 20);
}
float3 MaterialsUnpackRgb10(uint bits, bool sqrtSpace)
{
    const float3 v = float3(MaterialsFromUnorm(bits, 10u), MaterialsFromUnorm(bits >> 10, 10u), MaterialsFromUnorm(bits >> 20, 10u));
    return sqrtSpace ? v * v : v;
}

uint MaterialsSnorm16(float v)
{
    const float s = clamp(v, -1.0f, 1.0f) * 32767.0f;
    return (uint)(int)(s >= 0.0f ? floor(s + 0.5f) : -floor(-s + 0.5f)) & 0xffffu;
}
float MaterialsFromSnorm16(uint q)
{
    const int v = (int)(q << 16) >> 16;
    return max((float)v / 32767.0f, -1.0f);
}

float2 MaterialsOctEncode(float3 n)
{
    float2 e = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0f)
    {
        e = (1.0f - abs(e.yx)) * float2(e.x >= 0.0f ? 1.0f : -1.0f, e.y >= 0.0f ? 1.0f : -1.0f);
    }
    return e;
}
float3 MaterialsOctDecode(float2 e)
{
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    const float t = saturate(-n.z);
    n.x += n.x >= 0.0f ? -t : t;
    n.y += n.y >= 0.0f ? -t : t;
    return normalize(n);
}

bool MaterialsKindIsRegistered(uint kind) { return kind >= 16u && kind < 32u; }
uint MaterialsRecordPayloadWords(uint kind)
{
    return kind == 1u ? MATERIALS_RECORD_FUZZ_WORDS : (MaterialsKindIsRegistered(kind) ? MATERIALS_RECORD_REGISTERED_WORDS : MATERIALS_RECORD_SLAB_WORDS);
}

// F90 of a simple pixel (SlabRecord.h F90FromF0).
float3 MaterialsF90FromF0(float3 f0) { return saturate(f0 * 50.0f); }

// A medium closure's normal-incidence transmittance through its crossing (SlabRecord.cpp MediumTransmittance).
float3 MaterialsRecordMediumTransmittance(MaterialsClosure c)
{
    if (c.crossing <= 0.0f)
    {
        return 1.0f.xxx;
    }
    return pow(saturate(c.mediumTransmittance), c.crossing / max(c.mediumDistance, 1.0e-12f));
}

// --- Encoder ---------------------------------------------------------------------------------------------------------------

struct MaterialsEncodedSurface
{
    uint header;
    float4 baseColorOpacity; // as the targets take them; they quantize
    float4 normalRoughness;
    float4 specularAo;
    float4 emissive;
    uint recordWords; // 0 for a simple pixel
};

// The preorder of the alive tree: closure and split node ids in canonical order, and the shape word's tree code (a split: 1
// then its kind bit; a closure: 0).
void MaterialsFormPreorder(MaterialsForm f, out int closures[MATERIALS_RECORD_MAX_CLOSURES], out int splits[MATERIALS_RECORD_MAX_CLOSURES],
    out uint closureCount, out uint splitCount, out uint treeCode)
{
    closureCount = 0u;
    splitCount = 0u;
    treeCode = 0u;
    uint bit = 0u;
    [unroll]
    for (uint k = 0; k < MATERIALS_RECORD_MAX_CLOSURES; ++k)
    {
        closures[k] = 0;
        splits[k] = 0;
    }
    if (f.root < 0)
    {
        return;
    }
    int stack[MATERIALS_FORM_MAX_NODES];
    uint top = 0u;
    stack[top++] = f.root;
    [loop]
    for (uint step = 0; step < MATERIALS_FORM_MAX_NODES && top > 0u; ++step)
    {
        const int n = stack[--top];
        if (MaterialsFormIsLeaf(f, n))
        {
            if (closureCount < MATERIALS_RECORD_MAX_CLOSURES)
            {
                closures[closureCount] = n;
            }
            ++closureCount;
            ++bit;
        }
        else
        {
            treeCode |= (1u | (MaterialsFormIsLayer(f, n) ? 2u : 0u)) << bit;
            bit += 2u;
            if (splitCount < MATERIALS_RECORD_MAX_CLOSURES)
            {
                splits[splitCount] = n;
            }
            ++splitCount;
            stack[top++] = f.child1[n];
            stack[top++] = f.child0[n];
        }
    }
}

// Writes the record words through MATERIALS_RECORD_POOL_STORE at `offset` and returns the guide values and the header. The
// form is pruned of zero weights first; a form with no closure left stores a black simple pixel.
#ifdef MATERIALS_RECORD_POOL_STORE
MaterialsEncodedSurface MaterialsEncodeSurface(MaterialsForm f, uint offset)
{
    MaterialsFormPrune(f);
    int order[MATERIALS_RECORD_MAX_CLOSURES];
    int splitOrder[MATERIALS_RECORD_MAX_CLOSURES];
    uint n;
    uint splitCount;
    uint shape;
    MaterialsFormPreorder(f, order, splitOrder, n, splitCount, shape);
    n = min(n, MATERIALS_RECORD_MAX_CLOSURES);

    // The guide's closure sets (§2.2): base closures lie in no top; top-interface closures are the non-Fuzz closures beneath no
    // Layer whose top holds a non-Fuzz closure. topHasInterface: a node mask of such Layers.
    uint topHasInterface = 0u;
    uint inTop = 0u;   // closure positions in some top
    uint beneath = 0u; // closure positions beneath a Layer with an interface in its top
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_MAX_CLOSURES; ++i)
    {
        if (i >= n || f.closures[order[i]].kind == 1u)
        {
            continue;
        }
        int c = order[i];
        [loop]
        for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
        {
            const int p = f.parent[c];
            if (p < 0)
            {
                break;
            }
            topHasInterface |= f.side[c] == 0u ? 1u << (uint)p : 0u;
            c = p;
        }
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_MAX_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        int c = order[i];
        [loop]
        for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
        {
            const int p = f.parent[c];
            if (p < 0)
            {
                break;
            }
            if (MaterialsFormIsLayer(f, p))
            {
                inTop |= f.side[c] == 0u ? 1u << i : 0u;
                beneath |= f.side[c] == 1u && (topHasInterface & (1u << (uint)p)) != 0u ? 1u << i : 0u;
            }
            c = p;
        }
    }

    const float rootWeight = f.root >= 0 ? f.weight[f.root] : 0.0f;
    const float scale = rootWeight > 0.0f ? 1.0f / rootWeight : 0.0f;

    // Guide values and the basis table: basis 0 is the heaviest top-interface closure's normal.
    float3 diffuse = 0.0f.xxx;
    float3 f0 = 0.0f.xxx;
    float sigma = 0.0f;
    float baseWeight = 0.0f;
    float r4 = 0.0f;
    float topWeight = 0.0f;
    int guideClosure = -1;
    float guideWeight = -1.0f;
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_MAX_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        const MaterialsClosure c = f.closures[order[i]];
        const float w = f.weight[order[i]] * scale;
        if (c.kind == 1u)
        {
            continue;
        }
        if ((inTop & (1u << i)) == 0u)
        {
            diffuse += c.diffuseAlbedo * w;
            f0 += c.f0 * w;
            sigma += c.diffuseRoughness * w;
            baseWeight += w;
        }
        if ((beneath & (1u << i)) == 0u)
        {
            const float r = saturate(c.roughness);
            r4 += r * r * r * r * w;
            topWeight += w;
            if (w > guideWeight)
            {
                guideWeight = w;
                guideClosure = (int)i;
            }
        }
    }
    if (baseWeight > 0.0f)
    {
        diffuse /= baseWeight;
        f0 /= baseWeight;
        sigma /= baseWeight;
    }
    const float guideRoughness = topWeight > 0.0f ? sqrt(sqrt(r4 / topWeight)) : 1.0f;

    float3 bases[MATERIALS_RECORD_MAX_EXTRA_BASES + 1];
    bases[0] = n > 0u ? normalize(f.closures[order[guideClosure >= 0 ? guideClosure : 0]].normal) : float3(0.0f, 0.0f, 1.0f);
    uint basisCount = 1u;
    uint basisOf[MATERIALS_RECORD_MAX_CLOSURES];
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_MAX_CLOSURES; ++i)
    {
        basisOf[i] = 0u;
        if (i >= n)
        {
            continue;
        }
        const float3 normal = normalize(f.closures[order[i]].normal);
        uint best = 0u;
        float bestDot = -2.0f;
        [unroll]
        for (uint b = 0; b <= MATERIALS_RECORD_MAX_EXTRA_BASES; ++b)
        {
            const float d = b < basisCount ? dot(bases[b], normal) : -3.0f;
            if (d > bestDot)
            {
                bestDot = d;
                best = b;
            }
        }
        // One normal within 1e-6 of a basis uses it; past the table's 4 bases a normal takes the nearest (the fit merges
        // normals first; this is the backstop).
        if (bestDot < 1.0f - 1.0e-6f && basisCount <= MATERIALS_RECORD_MAX_EXTRA_BASES)
        {
            best = basisCount;
            bases[basisCount] = normal;
            ++basisCount;
        }
        basisOf[i] = best;
    }

    MaterialsEncodedSurface result;
    result.baseColorOpacity = float4(saturate(diffuse), saturate(f.coverage));
    result.normalRoughness = float4(bases[0], saturate(guideRoughness));
    result.specularAo = float4(sqrt(saturate(f0)), saturate(f.occlusion));
    result.emissive = float4(f.emission, saturate(sigma));
    result.recordWords = 0u;

    uint header = MATERIALS_RECORD_LAYOUT_VERSION | MATERIALS_HEADER_WRITTEN | (f.overlay ? MATERIALS_HEADER_OVERLAY : 0u);
    const MaterialsClosure first = f.closures[order[0]];
    const float3 f90Error = abs(first.f90 - MaterialsF90FromF0(first.f0));
    const bool simple = n == 1u && first.kind == 0u && (first.flags & MATERIALS_CLOSURE_GLINT) == 0u && max(f90Error.x, max(f90Error.y, f90Error.z)) <= 1.0e-6f;
    if (n == 0u || simple)
    {
        if (n == 0u)
        {
            result.baseColorOpacity.rgb = 0.0f.xxx;
            result.specularAo.rgb = 0.0f.xxx;
        }
        result.header = header | (1u << 4) | MATERIALS_HEADER_SIMPLE | MATERIALS_HEADER_SLAB;
        return result;
    }
    header |= n << 4;
    header |= (basisCount - 1u) << 10;

    // Shape word: the tree code (from the preorder walk), then the kinds at 10 + 5 i.
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_MAX_CLOSURES; ++i)
    {
        if (i < n)
        {
            shape |= (f.closures[order[i]].kind & 0x1fu) << (10u + 5u * i);
        }
    }
    uint word = 0u;
    MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), shape);

    // Presence fractions, one word per split in preorder; the state-sum flag: a node inside a Layer's top partially present.
    uint partial = 0u; // node mask: quantized fraction below 1
    [unroll]
    for (uint s = 0; s + 1u < MATERIALS_RECORD_MAX_CLOSURES; ++s)
    {
        if (s >= splitCount)
        {
            continue;
        }
        const int node = splitOrder[s];
        const int a = f.child0[node];
        const int b = f.child1[node];
        const uint qa = MaterialsUnorm(MaterialsFormFraction(f, a), 16u);
        uint qb = MaterialsUnorm(MaterialsFormFraction(f, b), 16u);
        if (MaterialsFormIsMix(f, node))
        {
            qb = min(qb, 65535u - qa);
        }
        partial |= (qa < 65535u ? 1u << (uint)a : 0u) | (qb < 65535u ? 1u << (uint)b : 0u);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), qa | (qb << 16));
    }
    bool stateSum = false;
    [unroll]
    for (uint s = 0; s + 1u < MATERIALS_RECORD_MAX_CLOSURES; ++s)
    {
        if (s >= splitCount || !MaterialsFormIsLayer(f, splitOrder[s]))
        {
            continue;
        }
        // Any node of the top's subtree (its root included) partially present.
        const int topNode = f.child0[splitOrder[s]];
        [unroll]
        for (uint m = 0; m < MATERIALS_FORM_MAX_NODES; ++m)
        {
            if ((partial & (1u << m)) == 0u)
            {
                continue;
            }
            int a = (int)m;
            [loop]
            for (uint k = 0; k < MATERIALS_FORM_MAX_NODES && a >= 0; ++k)
            {
                stateSum = stateSum || a == topNode;
                a = f.parent[a];
            }
        }
    }

    uint covers = 0u;
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_MAX_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        const MaterialsClosure c = f.closures[order[i]];
        const bool medium = (c.flags & MATERIALS_CLOSURE_MEDIUM) != 0u;
        header |= c.kind == 0u ? MATERIALS_HEADER_SLAB : (c.kind == 1u ? MATERIALS_HEADER_FUZZ : 0u);
        header |= MaterialsKindIsRegistered(c.kind) ? MATERIALS_HEADER_REGISTERED : 0u;
        header |= (c.flags & MATERIALS_CLOSURE_GLINT) != 0u && c.kind != 1u ? MATERIALS_HEADER_GLINT : 0u;
        if ((inTop & (1u << i)) != 0u)
        {
            ++covers;
            header |= c.kind == 1u ? MATERIALS_HEADER_FUZZ_COVER : (medium ? MATERIALS_HEADER_DIELECTRIC_COVER : MATERIALS_HEADER_OPAQUE_COVER);
        }
    }
    header |= covers << 7;
    header |= stateSum ? MATERIALS_HEADER_STATE_SUM : 0u;

    // Payloads in preorder.
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_MAX_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        const MaterialsClosure c = f.closures[order[i]];
        if (c.kind == 1u)
        {
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsPackRgb10(c.diffuseAlbedo, true));
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsUnorm(c.roughness, 16u) | (basisOf[i] << 16));
            continue;
        }
        const bool medium = (c.flags & MATERIALS_CLOSURE_MEDIUM) != 0u;
        const bool glint = (c.flags & MATERIALS_CLOSURE_GLINT) != 0u;
        const uint w0 = medium ? MaterialsPackRgb10(MaterialsRecordMediumTransmittance(c), false) | (1u << 30) : MaterialsPackRgb10(c.diffuseAlbedo, true);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), w0 | (glint ? 1u << 31 : 0u));
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsPackRgb10(c.f0, true) | (basisOf[i] << 30));
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsPackRgb10(c.f90, false));
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++),
            MaterialsUnorm(c.roughness, 16u) | (MaterialsUnorm(medium ? 1.0f : c.diffuseRoughness, 16u) << 16));
        if (MaterialsKindIsRegistered(c.kind))
        {
            // The kind's 16-byte record: the closure's record inputs as their bits (a per-kind GPU EncodeRecord is open).
            const uint4 r = asuint(c.record);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r.x);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r.y);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r.z);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r.w);
        }
    }
    // Extra bases, then glints in closure order.
    [unroll]
    for (uint b = 1; b <= MATERIALS_RECORD_MAX_EXTRA_BASES; ++b)
    {
        if (b < basisCount)
        {
            const float2 e = MaterialsOctEncode(bases[b]);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsSnorm16(e.x) | (MaterialsSnorm16(e.y) << 16));
        }
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_MAX_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        const MaterialsClosure c = f.closures[order[i]];
        if (c.kind == 1u || (c.flags & MATERIALS_CLOSURE_GLINT) == 0u)
        {
            continue;
        }
        uint4 g = f.glintWords[order[i]];
        g.y = (g.y & ~(63u << 26)) | (MaterialsUnorm(f.glintStrength[order[i]], 6u) << 26);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.x);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.y);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.z);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.w);
    }
    result.header = header;
    result.recordWords = word;
    return result;
}
#endif // MATERIALS_RECORD_POOL_STORE

// --- Decoder ---------------------------------------------------------------------------------------------------------------

// The form a pixel stores: guide values as the targets return them, the record read at `offset` (complex pixels). Returns an
// empty form (root NONE) for background and domain pixels; their emission, coverage and occlusion are still read.
#ifdef MATERIALS_RECORD_POOL_LOAD
MaterialsForm MaterialsDecodeSurface(uint header, float4 baseColorOpacity, float4 normalRoughness, float4 specularAo, float4 emissive, uint offset)
{
    MaterialsForm f = MaterialsFormEmpty();
    f.emission = emissive.rgb;
    f.coverage = baseColorOpacity.a;
    f.occlusion = specularAo.a;
    f.overlay = (header & MATERIALS_HEADER_OVERLAY) != 0u;
    if (header == 0u || (header & MATERIALS_HEADER_DOMAIN) != 0u)
    {
        return f;
    }
    const float l = length(normalRoughness.xyz);
    const float3 basis0 = l > 0.0f ? normalRoughness.xyz / l : float3(0.0f, 0.0f, 1.0f);
    if ((header & MATERIALS_HEADER_SIMPLE) != 0u)
    {
        MaterialsClosure c = MaterialsDefaultClosure();
        c.weight = 1.0f;
        c.diffuseAlbedo = baseColorOpacity.rgb;
        c.f0 = specularAo.rgb * specularAo.rgb;
        c.f90 = MaterialsF90FromF0(c.f0);
        c.roughness = normalRoughness.w;
        c.diffuseRoughness = emissive.w;
        c.normal = basis0;
        f.closures[0] = c;
        f.closureCount = 1u;
        f.nodeCount = 1u;
        f.weight[0] = 1.0f;
        f.alive[0] = true;
        f.root = 0;
        return f;
    }

    const uint n = clamp(MaterialsHeaderClosures(header), 1u, (uint)MATERIALS_RECORD_FORM_CLOSURES);
    f.closureCount = n;
    f.nodeCount = 2u * n - 1u;
    const uint shape = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 0u));

    // The tree code: a stack of splits whose children are still to come.
    int stack[MATERIALS_RECORD_FORM_CLOSURES];
    uint top = 0u;
    uint bit = 0u;
    uint nextClosure = 0u;
    uint nextSplit = 0u;
    [loop]
    for (uint step = 0; step < 2u * MATERIALS_RECORD_FORM_CLOSURES - 1u; ++step)
    {
        if (step >= 2u * n - 1u)
        {
            break;
        }
        int node;
        const bool split = ((shape >> bit) & 1u) != 0u && nextSplit + 1u < n;
        if (split)
        {
            node = (int)(n + nextSplit++);
            f.kind[node] = (int)((shape >> (bit + 1u)) & 1u);
            bit += 2u;
        }
        else
        {
            node = (int)min(nextClosure++, n - 1u);
            bit += 1u;
        }
        f.alive[node] = true;
        if (top == 0u)
        {
            f.root = node;
        }
        else
        {
            const int p = stack[top - 1u];
            const uint side = f.child0[p] < 0 ? 0u : 1u;
            MaterialsFormLink(f, p, side, node);
            if (side == 1u)
            {
                --top;
            }
        }
        if (split)
        {
            stack[top++] = node;
        }
    }

    // Fractions to weights, splits in preorder (a split's parent precedes it).
    f.weight[f.root] = 1.0f;
    [unroll]
    for (uint s = 0; s + 1u < MATERIALS_RECORD_FORM_CLOSURES; ++s)
    {
        if (s + 1u >= n)
        {
            continue;
        }
        const int node = (int)(n + s);
        const uint w = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 1u + s));
        f.weight[f.child0[node]] = f.weight[node] * MaterialsFromUnorm(w, 16u);
        f.weight[f.child1[node]] = f.weight[node] * MaterialsFromUnorm(w >> 16, 16u);
    }

    // Payloads.
    uint at = n;
    uint basisOf[MATERIALS_RECORD_FORM_CLOSURES];
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_FORM_CLOSURES; ++i)
    {
        basisOf[i] = 0u;
        if (i >= n)
        {
            continue;
        }
        MaterialsClosure c = MaterialsDefaultClosure();
        c.kind = (shape >> (10u + 5u * i)) & 0x1fu;
        c.weight = f.weight[i];
        c.emission = 0.0f.xxx;
        c.crossing = MaterialsFormInTop(f, (int)i) ? 1.0f : -1.0f;
        if (c.kind == 1u)
        {
            const uint w1 = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 1u));
            c.diffuseAlbedo = MaterialsUnpackRgb10(MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at)), true);
            c.roughness = MaterialsFromUnorm(w1, 16u);
            c.f0 = 0.0f.xxx;
            c.f90 = 0.0f.xxx;
            basisOf[i] = (w1 >> 16) & 3u;
            at += MATERIALS_RECORD_FUZZ_WORDS;
        }
        else
        {
            const uint w0 = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at));
            const uint w1 = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 1u));
            const uint w3 = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 3u));
            const bool medium = ((w0 >> 30) & 1u) != 0u;
            c.flags = (medium ? MATERIALS_CLOSURE_MEDIUM : 0u) | (((w0 >> 31) & 1u) != 0u ? MATERIALS_CLOSURE_GLINT : 0u);
            c.diffuseAlbedo = medium ? 0.0f.xxx : MaterialsUnpackRgb10(w0, true);
            c.mediumTransmittance = medium ? MaterialsUnpackRgb10(w0, false) : 1.0f.xxx;
            c.mediumDistance = 1.0f;
            c.f0 = MaterialsUnpackRgb10(w1, true);
            basisOf[i] = w1 >> 30;
            c.f90 = MaterialsUnpackRgb10(MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 2u)), false);
            c.roughness = MaterialsFromUnorm(w3, 16u);
            c.diffuseRoughness = medium ? 0.0f : MaterialsFromUnorm(w3 >> 16, 16u);
            at += MATERIALS_RECORD_SLAB_WORDS;
            if (MaterialsKindIsRegistered(c.kind))
            {
                c.record = asfloat(uint4(MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at)),
                    MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 1u)), MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 2u)),
                    MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 3u))));
                at += 4u;
            }
        }
        f.closures[i] = c;
    }
    float3 bases[MATERIALS_RECORD_MAX_EXTRA_BASES + 1];
    bases[0] = basis0;
    const uint extraBases = MaterialsHeaderExtraBases(header);
    [unroll]
    for (uint b = 1; b <= MATERIALS_RECORD_MAX_EXTRA_BASES; ++b)
    {
        bases[b] = basis0;
        if (b <= extraBases)
        {
            const uint w = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at++));
            bases[b] = MaterialsOctDecode(float2(MaterialsFromSnorm16(w), MaterialsFromSnorm16(w >> 16)));
        }
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_RECORD_FORM_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        f.closures[i].normal = bases[min(basisOf[i], extraBases)];
        if ((f.closures[i].flags & MATERIALS_CLOSURE_GLINT) != 0u)
        {
            uint4 g;
            g.x = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at));
            g.y = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 1u));
            g.z = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 2u));
            g.w = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 3u));
            at += MATERIALS_RECORD_GLINT_WORDS;
            f.glintStrength[i] = MaterialsFromUnorm(g.y >> 26, 6u);
            f.glintWords[i] = g;
        }
    }
    return f;
}
#endif // MATERIALS_RECORD_POOL_LOAD

#endif // MATERIALS_SURFACE_RECORD_HLSLI
