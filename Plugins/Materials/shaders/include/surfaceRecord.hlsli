#ifndef MATERIALS_SURFACE_RECORD_HLSLI
#define MATERIALS_SURFACE_RECORD_HLSLI

// Storage layout 11 on the GPU (docs/material/Materials_Storage_Layout.md, the normative text; Materials_Surface_Gpu.md §3):
// the twin of SlabCore's SlabRecord.cpp, bit for bit. A covered pixel is:
//   - the guide targets: BaseColorOpacity (unorm8: diffuse, coverage), NormalRoughness (half: basis 0, roughness), SpecularAo
//     (unorm8: sqrt F0, occlusion), Emissive (half: emission, EON sigma). The encoder returns them as floats; the targets
//     quantize. The decoder takes them as the targets return them.
//   - the header (R32_UInt);
//   - a record in the per-frame pool, complex pixels only (and layout 11's simple SUBSURFACE pixels, one unit). Word k of the record whose offset target holds O is at pool word
//     O + 32 k (MaterialsRecordOffset). The includer defines the pool's accessors:
//         MATERIALS_RECORD_POOL_STORE(address, value)   (encoder)
//         MATERIALS_RECORD_POOL_LOAD(address)           (decoder; a uint)
//
// The encoder takes a canonical tree (MaterialsTree, surfaceForm.hlsli: pruned, closures in preorder) that carries its folded
// emission (MaterialsTreeFoldEmission), or a fitted form (at most 4 closures, 3 extra normals), which it converts. The decoder
// returns the canonical tree (MaterialsDecodeTree), or that tree as a form with the CPU's node ids (MaterialsDecodeSurface).
// Both keep every array in registers (Materials_Renderer_Storage.md §8).

#include "MaterialsShaders/include/surfaceForm.hlsli"
#include "MaterialsShaders/include/surfaceHeader.hlsli"

#define MATERIALS_RECORD_MAX_CLOSURES 4u
#define MATERIALS_RECORD_MAX_EXTRA_BASES 3u
#define MATERIALS_RECORD_BLOCK 32u
#define MATERIALS_RECORD_SLAB_WORDS 4u
#define MATERIALS_RECORD_FUZZ_WORDS 2u
#define MATERIALS_RECORD_GLINT_WORDS 4u
#define MATERIALS_RECORD_MAX_EXTENSIONS 4u
// A decoded tree holds MATERIALS_TREE_CLOSURES closures (surfaceForm.hlsli): layout 9's 4, or fewer where the includer sizes
// the form for a lighting class.

// The header's bits and classes are surfaceHeader.hlsli's.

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
// A closure payload's words: a registered kind's is the Slab payload and its record (ClosureKindModel::RecordWords: 4 or 8).
uint MaterialsRecordPayloadWords(uint kind)
{
    return kind == 1u ? MATERIALS_RECORD_FUZZ_WORDS
                      : (MaterialsKindIsRegistered(kind) ? MATERIALS_RECORD_SLAB_WORDS + SlabRegisteredClosureKindRecordWords(kind) : MATERIALS_RECORD_SLAB_WORDS);
}

// The extension table word (§5.6) of a tree's extensions, 0 when storage needs none: it is used exactly when one is not a
// glint or a closure carries two. Bits 0-2 the count (at most 4), entry e at 3 + 7e: the closure (2 bits), then the kind.
uint MaterialsTreeExtensionTable(MaterialsTree t)
{
#if MATERIALS_REGISTERED_EXTENSIONS
    uint table = 0u;
    uint entries = 0u;
    bool needed = false;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        const uint list = i < t.count ? MaterialsClosureExtensionList(t.closures[i]) : 0u;
        [unroll]
        for (uint k = 0; k < 2u; ++k)
        {
            const uint kind = MaterialsExtensionListKind(list, k);
            const bool present = k < MaterialsExtensionListCount(list) && entries < MATERIALS_RECORD_MAX_EXTENSIONS;
            needed = needed || (present && (kind != 0u || k > 0u));
            table |= present ? (i | (kind << 2)) << (3u + 7u * entries) : 0u;
            entries += present ? 1u : 0u;
        }
    }
    return needed ? table | entries : 0u;
#else
    return 0u;
#endif
}

// F90 of a simple pixel (SlabRecord.h F90FromF0).
float3 MaterialsF90FromF0(float3 f0) { return saturate(f0 * 50.0f); }

// The tree's simple projection: its guide closure alone, as a Slab at full weight (what the guide targets hold anyway). For a
// pixel whose record does not fit (material evaluation, the compose pass). The closure is chosen with selects over constant
// indices, so the tree stays in registers.
MaterialsTree MaterialsTreeSimpleProjection(MaterialsTree t)
{
    const int guide = max(MaterialsTreeGuideClosure(t), 0);
    MaterialsClosure c = t.closures[0];
    [unroll]
    for (uint i = 1; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if ((int)i == guide)
        {
            c = t.closures[i];
        }
    }
    c.kind = 0u;
    c.flags &= ~MATERIALS_CLOSURE_MEDIUM;
    MaterialsClosureSetExtensionList(c, 0u);
    c.f90 = MaterialsF90FromF0(c.f0);
    MaterialsTree p = MaterialsTreeEmpty();
    p.count = t.count > 0u ? 1u : 0u;
    p.closures[0] = c;
    p.weight[0] = 1.0f;
    p.coverage = t.coverage;
    p.occlusion = t.occlusion;
    p.emission = t.emission;
    p.overlay = t.overlay;
    return p;
}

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

// Writes a canonical tree's record words through MATERIALS_RECORD_POOL_STORE at `offset` and returns the guide values and the
// header. The tree is pruned (MaterialsTreeFromForm, or a writer that builds it directly); one with no closure stores a black
// simple pixel. Every loop runs over constant closure indices or tree ranges, so no array leaves registers.
#ifdef MATERIALS_RECORD_POOL_STORE
MaterialsEncodedSurface MaterialsEncodeTree(MaterialsTree t, uint offset)
{
    const uint n = t.count;

    // The guide's closure sets (§2.2): base closures lie in no top; top-interface closures are the non-Fuzz closures beneath no
    // Layer whose top holds a non-Fuzz closure.
    const uint interfaces = MaterialsTreeInterfaces(t);
    uint inTop;
    uint beneath;
    MaterialsTreeLayerMasks(t, interfaces, inTop, beneath);

    const float rootWeight = MaterialsTreeRootWeight(t);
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
    // Selects, no branches, and fields read in place: written with a closure copy and `continue`, DXC left this loop rolled in
    // material evaluation, and the tree's closure fields and weights went to local memory.
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        const float w = t.weight[i] * scale;
        const bool interfaceClosure = i < n && t.closures[i].kind != 1u;
        const bool base = interfaceClosure && (inTop & (1u << i)) == 0u;
        const bool top = interfaceClosure && (beneath & (1u << i)) == 0u;
        diffuse += base ? t.closures[i].diffuseAlbedo * w : 0.0f.xxx;
        f0 += base ? t.closures[i].f0 * w : 0.0f.xxx;
        sigma += base ? t.closures[i].diffuseRoughness * w : 0.0f;
        baseWeight += base ? w : 0.0f;
        const float r = saturate(t.closures[i].roughness);
        r4 += top ? r * r * r * r * w : 0.0f;
        topWeight += top ? w : 0.0f;
        const bool heavier = top && w > guideWeight;
        guideClosure = heavier ? (int)i : guideClosure;
        guideWeight = heavier ? w : guideWeight;
    }
    if (baseWeight > 0.0f)
    {
        diffuse /= baseWeight;
        f0 /= baseWeight;
        sigma /= baseWeight;
    }
    const float guideRoughness = topWeight > 0.0f ? sqrt(sqrt(r4 / topWeight)) : 1.0f;

    float3 bases[MATERIALS_RECORD_MAX_EXTRA_BASES + 1];
    [unroll]
    for (uint b = 0; b <= MATERIALS_RECORD_MAX_EXTRA_BASES; ++b)
    {
        bases[b] = 0.0f.xxx;
    }
    bases[0] = n > 0u ? normalize(MaterialsTreeNormal(t, guideClosure >= 0 ? (uint)guideClosure : 0u)) : float3(0.0f, 0.0f, 1.0f);
    uint basisCount = 1u;
    uint basisOf[MATERIALS_TREE_CLOSURES];
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        basisOf[i] = 0u;
        if (i >= n)
        {
            continue;
        }
        const float3 normal = normalize(t.closures[i].normal);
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
            [unroll]
            for (uint b = 1; b <= MATERIALS_RECORD_MAX_EXTRA_BASES; ++b)
            {
                bases[b] = b == basisCount ? normal : bases[b];
            }
            ++basisCount;
        }
        basisOf[i] = best;
    }

    MaterialsEncodedSurface result;
    result.baseColorOpacity = float4(saturate(diffuse), saturate(t.coverage));
    result.normalRoughness = float4(bases[0], saturate(guideRoughness));
    result.specularAo = float4(sqrt(saturate(f0)), saturate(t.occlusion));
    result.emissive = float4(t.emission, saturate(sigma));
    result.recordWords = 0u;

    uint header = MATERIALS_RECORD_LAYOUT_VERSION | MATERIALS_HEADER_WRITTEN | (t.overlay ? MATERIALS_HEADER_OVERLAY : 0u);
    const MaterialsClosure first = t.closures[0];
    const float3 f90Error = abs(first.f90 - MaterialsF90FromF0(first.f0));
    const uint firstList = MaterialsClosureExtensionList(first);
    // Layout 11 (OP10.8, D149): a lone Slab closure whose only extension is SUBSURFACE (an Interior, which lighting skips) is simple
    // too, lit from the guide targets; its record is the extension's one unit (MaterialsSimpleSubsurfaceWords). Only a writer that
    // allocated a record passes a tree with an extension (every writer counts one as complex), so the offset is the pixel's.
#if MATERIALS_REGISTERED_EXTENSIONS && SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
    const bool simpleSubsurface = n == 1u && MaterialsExtensionListCount(firstList) == 1u
        && MaterialsExtensionListKind(firstList, 0u) == MATERIALS_SUBSURFACE_EXTENSION_ID;
#else
    const bool simpleSubsurface = false;
#endif
    const bool simple = n == 1u && first.kind == 0u && (firstList == 0u || simpleSubsurface) && max(f90Error.x, max(f90Error.y, f90Error.z)) <= 1.0e-6f;
    if (n == 0u || simple)
    {
        if (n == 0u)
        {
            result.baseColorOpacity.rgb = 0.0f.xxx;
            result.specularAo.rgb = 0.0f.xxx;
        }
        result.header = header | (1u << 4) | MATERIALS_HEADER_SIMPLE | MATERIALS_HEADER_SLAB;
#if MATERIALS_REGISTERED_EXTENSIONS && SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
        if (n == 1u && simpleSubsurface)
        {
            uint4 g = t.extensionWords[0][0];
            g.x = (g.x & ~(63u << 26)) | (MaterialsUnorm(t.extensionStrength[0][0], 6u) << 26);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, 0u), g.x);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, 1u), g.y);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, 2u), g.z);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, 3u), g.w);
            result.header |= MATERIALS_HEADER_INTERIOR | MATERIALS_HEADER_SUBSURFACE;
            result.recordWords = 4u;
        }
#endif
        return result;
    }
    header |= n << 4;
    header |= (basisCount - 1u) << 10;

    // The shape word's tree code: the preorder (a split: 1 then its kind bit; a closure: 0). A node's preorder rank counts the
    // nodes that contain it or end before it starts; its bit, that rank plus the splits among them (2 bits each). The
    // fraction words follow in the splits' preorder, then the state-sum flag: a node inside a Layer's top partially present.
    uint shape = 0u;
    uint partial = 0u; // slot mask: quantized fraction below 1
    [unroll]
    for (uint lo = 0; lo < MATERIALS_TREE_CLOSURES; ++lo)
    {
        [unroll]
        for (uint hi = lo; hi < MATERIALS_TREE_CLOSURES; ++hi)
        {
            if (!MaterialsTreeExists(t, lo, hi))
            {
                continue;
            }
            uint before = 0u;
            uint splitsBefore = 0u;
            [unroll]
            for (uint a = 0; a < MATERIALS_TREE_CLOSURES; ++a)
            {
                [unroll]
                for (uint b = a; b < MATERIALS_TREE_CLOSURES; ++b)
                {
                    const bool contains = a <= lo && b >= hi && (a != lo || b != hi);
                    const bool counted = MaterialsTreeExists(t, a, b) && (contains || b < lo);
                    before += counted ? 1u : 0u;
                    splitsBefore += counted && a != b ? 1u : 0u;
                }
            }
            if (lo == hi)
            {
                continue;
            }
            shape |= (1u | (MaterialsTreeIsLayer(t, lo, hi) ? 2u : 0u)) << (before + splitsBefore);
            const uint m = MaterialsTreeSplitAt(t, lo, hi);
            float wa = 0.0f;
            float wb = 0.0f;
            MATERIALS_TREE_CHILDREN(t.weight, lo, hi, m, wa, wb)
            const float w = t.weight[MaterialsTreeSlot(lo, hi)];
            const uint qa = MaterialsUnorm(w > 0.0f ? saturate(wa / w) : 0.0f, 16u);
            uint qb = MaterialsUnorm(w > 0.0f ? saturate(wb / w) : 0.0f, 16u);
            if (!MaterialsTreeIsLayer(t, lo, hi))
            {
                qb = min(qb, 65535u - qa);
            }
            partial |= (qa < 65535u ? 1u << MaterialsTreeSlot(lo, m) : 0u) | (qb < 65535u ? 1u << MaterialsTreeSlot(m + 1u, hi) : 0u);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, 1u + splitsBefore), qa | (qb << 16));
        }
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if (i < n)
        {
            shape |= (t.closures[i].kind & 0x1fu) << (10u + 5u * i);
        }
    }
    MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, 0u), shape);
    uint word = n; // the shape word and n - 1 fraction words

    bool stateSum = false;
    [unroll]
    for (uint a = 0; a < MATERIALS_TREE_CLOSURES; ++a)
    {
        [unroll]
        for (uint b = a + 1u; b < MATERIALS_TREE_CLOSURES; ++b)
        {
            if (!MaterialsTreeExists(t, a, b) || !MaterialsTreeIsLayer(t, a, b))
            {
                continue;
            }
            // Any node of the top's subtree (its root included) partially present.
            const uint m = MaterialsTreeSplitAt(t, a, b);
            [unroll]
            for (uint lo = a; lo <= b; ++lo)
            {
                [unroll]
                for (uint hi = lo; hi <= b; ++hi)
                {
                    stateSum = stateSum || (hi <= m && MaterialsTreeExists(t, lo, hi) && ((partial >> MaterialsTreeSlot(lo, hi)) & 1u) != 0u);
                }
            }
        }
    }

    uint covers = 0u;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        const MaterialsClosure c = t.closures[i];
        const bool medium = (c.flags & MATERIALS_CLOSURE_MEDIUM) != 0u;
        header |= c.kind == 0u ? MATERIALS_HEADER_SLAB : (c.kind == 1u ? MATERIALS_HEADER_FUZZ : 0u);
        header |= MaterialsKindIsRegistered(c.kind) ? MATERIALS_HEADER_REGISTERED : 0u;
        header |= MaterialsClosureExtensionList(c) != 0u ? MATERIALS_HEADER_EXTENSIONS : 0u;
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
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        const MaterialsClosure c = t.closures[i];
        if (c.kind == 1u)
        {
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsPackRgb10(c.diffuseAlbedo, true));
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsUnorm(c.roughness, 16u) | (basisOf[i] << 16));
            continue;
        }
        const bool medium = (c.flags & MATERIALS_CLOSURE_MEDIUM) != 0u;
        const bool extended = MaterialsClosureExtensionList(c) != 0u;
        const uint w0 = medium ? MaterialsPackRgb10(MaterialsRecordMediumTransmittance(c), false) | (1u << 30) : MaterialsPackRgb10(c.diffuseAlbedo, true);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), w0 | (extended ? 1u << 31 : 0u));
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsPackRgb10(c.f0, true) | (basisOf[i] << 30));
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsPackRgb10(c.f90, false));
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++),
            MaterialsUnorm(c.roughness, 16u) | (MaterialsUnorm(medium ? 1.0f : c.diffuseRoughness, 16u) << 16));
        if (MaterialsKindIsRegistered(c.kind))
        {
            // The kind's record, as the kernel encoded it (SlabRegisteredClosureKindEncodeRecord): 4 words, or 8.
            const uint4 r = asuint(c.record);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r.x);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r.y);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r.z);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r.w);
#if SLAB_REGISTERED_RECORD_WORDS > 4
            if (SlabRegisteredClosureKindRecordWords(c.kind) > 4u)
            {
                const uint4 r1 = asuint(c.record1);
                MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r1.x);
                MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r1.y);
                MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r1.z);
                MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), r1.w);
            }
#endif
        }
    }
    // Extra bases, then the extensions in closure order (§5.6): one glint per flagged closure without the table (layout 7's
    // bytes), else the table word and each payload at its kind's size.
    [unroll]
    for (uint b = 1; b <= MATERIALS_RECORD_MAX_EXTRA_BASES; ++b)
    {
        if (b < basisCount)
        {
            const float2 e = MaterialsOctEncode(bases[b]);
            MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), MaterialsSnorm16(e.x) | (MaterialsSnorm16(e.y) << 16));
        }
    }
#if MATERIALS_REGISTERED_EXTENSIONS
    const uint table = MaterialsTreeExtensionTable(t);
    if (table != 0u)
    {
        header |= MATERIALS_HEADER_EXTENSION_TABLE;
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), table);
    }
    uint entries = 0u;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        const uint list = i < n ? MaterialsClosureExtensionList(t.closures[i]) : 0u;
        [unroll]
        for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
        {
            if (k >= MaterialsExtensionListCount(list) || entries >= MATERIALS_RECORD_MAX_EXTENSIONS)
            {
                continue;
            }
            ++entries;
            const uint kind = MaterialsExtensionListKind(list, k);
#if SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
            header |= MaterialsExtensionIsInterior(kind) ? MATERIALS_HEADER_INTERIOR : 0u;
            header |= kind == MATERIALS_SUBSURFACE_EXTENSION_ID ? MATERIALS_HEADER_SUBSURFACE : 0u;
#endif
            const uint strengthWord = kind == 0u ? 1u : 0u;
            const uint strength = MaterialsUnorm(t.extensionStrength[i][k], 6u) << 26;
            const uint units = MaterialsExtensionUnits(kind);
            [unroll]
            for (uint u = 0; u < MATERIALS_EXTENSION_SLOT_UNITS; ++u)
            {
                if (u >= units)
                {
                    continue;
                }
                uint4 g = t.extensionWords[i][k * MATERIALS_EXTENSION_SLOT_UNITS + u];
                g.x = u == 0u && strengthWord == 0u ? (g.x & ~(63u << 26)) | strength : g.x;
                g.y = u == 0u && strengthWord == 1u ? (g.y & ~(63u << 26)) | strength : g.y;
                MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.x);
                MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.y);
                MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.z);
                MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.w);
            }
        }
    }
#else
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        const MaterialsClosure c = t.closures[i];
        if (i >= n || c.kind == 1u || (c.flags & MATERIALS_CLOSURE_GLINT) == 0u)
        {
            continue;
        }
        uint4 g = t.extensionWords[i][0];
        g.y = (g.y & ~(63u << 26)) | (MaterialsUnorm(t.extensionStrength[i][0], 6u) << 26);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.x);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.y);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.z);
        MATERIALS_RECORD_POOL_STORE(MaterialsRecordAddress(offset, word++), g.w);
    }
#endif
    result.header = header;
    result.recordWords = word;
    return result;
}

// A fitted form (at most 4 closures alive): its canonical tree (pruned, MaterialsTreeFromForm), encoded.
MaterialsEncodedSurface MaterialsEncodeSurface(MaterialsForm f, uint offset)
{
    return MaterialsEncodeTree(MaterialsTreeFromForm(f), offset);
}
#endif // MATERIALS_RECORD_POOL_STORE

// --- Decoder ---------------------------------------------------------------------------------------------------------------

#ifdef MATERIALS_RECORD_POOL_LOAD
// Layout 11 (OP10.8): a simple pixel's SUBSURFACE words (header MATERIALS_HEADER_SIMPLE and MATERIALS_HEADER_SUBSURFACE), its
// record's one unit at `offset`, the slot's strength still in word 0's bits 26-31 (as a complex record stores it).
uint4 MaterialsSimpleSubsurfaceWords(uint offset)
{
    return uint4(MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 0u)), MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 1u)),
        MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 2u)), MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 3u)));
}
#endif

// The canonical tree a pixel stores: guide values as the targets return them, the record read at `offset` (complex pixels).
// Returns an empty tree (count 0) for background and domain pixels; their emission, coverage and occlusion are still read.
// The tree code is parsed per token, each token at a constant index, so the result stays in registers.
#ifdef MATERIALS_RECORD_POOL_LOAD
MaterialsTree MaterialsDecodeTree(uint header, float4 baseColorOpacity, float4 normalRoughness, float4 specularAo, float4 emissive, uint offset)
{
    MaterialsTree t = MaterialsTreeEmpty();
    t.emission = emissive.rgb;
    t.coverage = baseColorOpacity.a;
    t.occlusion = specularAo.a;
    t.overlay = (header & MATERIALS_HEADER_OVERLAY) != 0u;
    if (header == 0u || (header & MATERIALS_HEADER_DOMAIN) != 0u)
    {
        return t;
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
        t.closures[0] = c;
        t.count = 1u;
        t.weight[0] = 1.0f;
#if MATERIALS_REGISTERED_EXTENSIONS && SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
        // Layout 11: a simple pixel's SUBSURFACE, its record's one unit.
        if ((header & MATERIALS_HEADER_SUBSURFACE) != 0u)
        {
            uint4 g;
            g.x = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 0u));
            g.y = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 1u));
            g.z = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 2u));
            g.w = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 3u));
            t.extensionStrength[0][0] = MaterialsFromUnorm(g.x >> 26, 6u);
            t.extensionWords[0][0] = uint4(g.x & ~(63u << 26), g.y, g.z, g.w);
            MaterialsClosureSetExtensionList(t.closures[0], MaterialsExtensionListAppend(0u, MATERIALS_SUBSURFACE_EXTENSION_ID));
        }
#endif
        return t;
    }

    const uint n = clamp(MaterialsHeaderClosures(header), 1u, (uint)MATERIALS_TREE_CLOSURES);
    t.count = n;
    const uint shape = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 0u));

    // The tree code's tokens in preorder (2n - 1 of them): which are splits, their kinds, the closures before each.
#define MATERIALS_RECORD_TOKENS (2 * MATERIALS_TREE_CLOSURES - 1)
    uint tokenSplit = 0u;
    uint tokenLayer = 0u;
    uint leafBefore[MATERIALS_RECORD_TOKENS];
    uint bit = 0u;
    uint leaves = 0u;
    uint splitsSeen = 0u;
    [unroll]
    for (uint k = 0; k < MATERIALS_RECORD_TOKENS; ++k)
    {
        leafBefore[k] = min(leaves, n - 1u);
        const bool active = k + 1u < 2u * n;
        const bool split = active && ((shape >> bit) & 1u) != 0u && splitsSeen + 1u < n;
        if (split)
        {
            tokenSplit |= 1u << k;
            tokenLayer |= ((shape >> (bit + 1u)) & 1u) << k;
            bit += 2u;
            ++splitsSeen;
        }
        else if (active)
        {
            bit += 1u;
            ++leaves;
        }
    }
    // Each split's range and point: its subtree ends where the tokens' open slots reach 0, its first child where they reach 1.
    // Its fractions are the record's word 1 + (its rank among splits).
    float2 fractions[MATERIALS_TREE_SLOTS];
    [unroll]
    for (uint s = 0; s < MATERIALS_TREE_SLOTS; ++s)
    {
        fractions[s] = 0.0f.xx;
    }
    [unroll]
    for (uint k = 0; k < MATERIALS_RECORD_TOKENS; ++k)
    {
        if (((tokenSplit >> k) & 1u) == 0u)
        {
            continue;
        }
        const uint lo = leafBefore[k];
        uint m = lo;
        uint hi = lo;
        int open = 1;
        bool firstDone = false;
        bool done = false;
        [unroll]
        for (uint u = k; u < MATERIALS_RECORD_TOKENS; ++u)
        {
            if (!done)
            {
                open += ((tokenSplit >> u) & 1u) != 0u ? 1 : -1;
                if (!firstDone && u > k && open == 1)
                {
                    firstDone = true;
                    m = leafBefore[u];
                }
                if (open == 0)
                {
                    done = true;
                    hi = leafBefore[u];
                }
            }
        }
        if (hi <= lo || m >= hi)
        {
            continue; // a malformed code
        }
        MaterialsTreeSetSplit(t, lo, hi, m, ((tokenLayer >> k) & 1u) != 0u);
        const uint w = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 1u + countbits(tokenSplit & ((1u << k) - 1u))));
        const float2 q = float2(MaterialsFromUnorm(w, 16u), MaterialsFromUnorm(w >> 16, 16u));
        const uint slot = MaterialsTreeSlot(lo, hi);
        [unroll]
        for (uint s = MATERIALS_TREE_CLOSURES; s < MATERIALS_TREE_SLOTS; ++s)
        {
            fractions[s] = s == slot ? q : fractions[s];
        }
    }
    // Fractions to weights, parents (longer ranges) first.
    [unroll]
    for (uint hi = 0; hi < MATERIALS_TREE_CLOSURES; ++hi)
    {
        t.weight[MaterialsTreeSlot(0u, hi)] = hi + 1u == n ? 1.0f : 0.0f;
    }
    [unroll]
    for (uint len = MATERIALS_TREE_CLOSURES - 1u; len >= 1u; --len)
    {
        [unroll]
        for (uint a = 0; a + len < MATERIALS_TREE_CLOSURES; ++a)
        {
            const uint b = a + len;
            if (!MaterialsTreeExists(t, a, b))
            {
                continue;
            }
            const uint m = MaterialsTreeSplitAt(t, a, b);
            const float w = t.weight[MaterialsTreeSlot(a, b)];
            const float2 q = fractions[MaterialsTreeSlot(a, b)];
            [unroll]
            for (uint at = a; at < b; ++at)
            {
                if (m == at)
                {
                    t.weight[MaterialsTreeSlot(a, at)] = w * q.x;
                    t.weight[MaterialsTreeSlot(at + 1u, b)] = w * q.y;
                }
            }
        }
    }

    // Payloads.
    uint inTop;
    uint beneath;
    MaterialsTreeLayerMasks(t, ~0u, inTop, beneath);
    uint at = n;
    uint basisOf[MATERIALS_TREE_CLOSURES];
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        basisOf[i] = 0u;
        if (i >= n)
        {
            continue;
        }
        MaterialsClosure c = MaterialsDefaultClosure();
        c.kind = (shape >> (10u + 5u * i)) & 0x1fu;
        c.weight = t.weight[i];
        c.emission = 0.0f.xxx;
        c.crossing = (inTop & (1u << i)) != 0u ? 1.0f : -1.0f;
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
#if SLAB_REGISTERED_RECORD_WORDS > 4
                if (SlabRegisteredClosureKindRecordWords(c.kind) > 4u)
                {
                    c.record1 = asfloat(uint4(MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at)),
                        MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 1u)), MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 2u)),
                        MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 3u))));
                    at += 4u;
                }
#endif
            }
        }
        t.closures[i] = c;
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
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        const uint basis = min(basisOf[i], extraBases);
        float3 normal = bases[0];
        [unroll]
        for (uint b = 1; b <= MATERIALS_RECORD_MAX_EXTRA_BASES; ++b)
        {
            normal = basis == b ? bases[b] : normal;
        }
        t.closures[i].normal = normal;
#if !MATERIALS_REGISTERED_EXTENSIONS
        if ((t.closures[i].flags & MATERIALS_CLOSURE_GLINT) != 0u)
        {
            uint4 g;
            g.x = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at));
            g.y = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 1u));
            g.z = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 2u));
            g.w = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 3u));
            at += MATERIALS_RECORD_GLINT_WORDS;
            t.extensionStrength[i][0] = MaterialsFromUnorm(g.y >> 26, 6u);
            t.extensionWords[i][0] = uint4(g.x, g.y & ~(63u << 26), g.z, g.w); // the strength bits clear, as the CPU's
        }
#endif
    }
#if MATERIALS_REGISTERED_EXTENSIONS
    // The extensions (§5.6): without the table, a glint per closure whose payload has the extension bit (decoded above as the
    // glint flag); with it, the table's entries in order, each appended to its closure's list. Every write is a select over
    // constant (closure, slot) pairs, so the tree stays in registers.
    uint lists[MATERIALS_TREE_CLOSURES];
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        lists[i] = 0u;
    }
    uint table = 0u;
    uint entryCount = 0u;
    if ((header & MATERIALS_HEADER_EXTENSION_TABLE) != 0u)
    {
        table = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at++));
        entryCount = min(table & 7u, MATERIALS_RECORD_MAX_EXTENSIONS);
    }
    else
    {
        // The glint-flagged closures in order, as table entries of kind 0.
        [unroll]
        for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
        {
            const bool glint = i < n && (t.closures[i].flags & MATERIALS_CLOSURE_GLINT) != 0u;
            table |= glint ? i << (3u + 7u * entryCount) : 0u;
            entryCount += glint ? 1u : 0u;
        }
    }
    [unroll]
    for (uint e = 0; e < MATERIALS_RECORD_MAX_EXTENSIONS; ++e)
    {
        if (e >= entryCount)
        {
            continue;
        }
        const uint entry = (table >> (3u + 7u * e)) & 0x7fu;
        const uint closure = entry & 3u;
        const uint kind = entry >> 2;
        const uint units = MaterialsExtensionUnits(kind);
        const uint strengthWord = kind == 0u ? 1u : 0u;
        uint slot = 0u;
        [unroll]
        for (uint j = 0; j < MATERIALS_TREE_CLOSURES; ++j)
        {
            slot = j == closure ? MaterialsExtensionListCount(lists[j]) : slot;
        }
        [unroll]
        for (uint u = 0; u < MATERIALS_EXTENSION_SLOT_UNITS; ++u)
        {
            if (u >= units)
            {
                continue;
            }
            uint4 g;
            g.x = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at));
            g.y = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 1u));
            g.z = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 2u));
            g.w = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, at + 3u));
            at += 4u;
            const float strength = MaterialsFromUnorm((strengthWord == 0u ? g.x : g.y) >> 26, 6u);
            g.x = u == 0u && strengthWord == 0u ? g.x & ~(63u << 26) : g.x;
            g.y = u == 0u && strengthWord == 1u ? g.y & ~(63u << 26) : g.y;
            [unroll]
            for (uint j = 0; j < MATERIALS_TREE_CLOSURES; ++j)
            {
                [unroll]
                for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
                {
                    [flatten]
                    if (j == closure && k == slot)
                    {
                        t.extensionWords[j][k * MATERIALS_EXTENSION_SLOT_UNITS + u] = g;
                        t.extensionStrength[j][k] = u == 0u ? strength : t.extensionStrength[j][k];
                    }
                }
            }
        }
        [unroll]
        for (uint j = 0; j < MATERIALS_TREE_CLOSURES; ++j)
        {
            lists[j] = j == closure && slot < MATERIALS_EXTENSION_SLOTS ? MaterialsExtensionListAppend(lists[j], kind) : lists[j];
        }
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        MaterialsClosureSetExtensionList(t.closures[i], lists[i]);
    }
#endif
    return t;
}

// The form a pixel stores, with the CPU's canonical node ids (MaterialsFormFromTree): closures and splits in preorder, weights
// relative to the root's, every closure's normal from its basis. Lighting takes the tree (MaterialsDecodeTree).
MaterialsForm MaterialsDecodeSurface(uint header, float4 baseColorOpacity, float4 normalRoughness, float4 specularAo, float4 emissive, uint offset)
{
    return MaterialsFormFromTree(MaterialsDecodeTree(header, baseColorOpacity, normalRoughness, specularAo, emissive, offset));
}
#endif // MATERIALS_RECORD_POOL_LOAD

#endif // MATERIALS_SURFACE_RECORD_HLSLI
