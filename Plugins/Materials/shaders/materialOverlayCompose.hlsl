// The compose pass (Materials_Overhaul_Plan.md §7, OP7.5; Materials_Blend_Approach_Study.md R0; MaterialEvaluation.h
// Stage::Compose): the screen overlay composed over the stored surface after material evaluation, one shader for every program.
//
// Each pixel the overlay covers (include/overlayLayers.hlsli):
//   1. decodes its stored surface (MaterialsDecodeTree: the guide targets, header and record); background and domain pixels keep
//      theirs;
//   2. composes the overlay's slab over it, MixOver or LayerOver at the overlay's coverage (surfaceCompose.hlsli). The endpoints
//      are branches: coverage 0 leaves the pixel untouched, MixOver at 1 stores the slab alone;
//   3. refits the composed form with the plan for its stored shape (Materials/ComposePlans.h: found by the shape's key in the
//      plan table, ops run by MaterialsFitApplyOp). A shape with no plan composes only when the composed form is within the high
//      budget as it is; otherwise the pixel keeps its surface;
//   4. stores it again: the guide targets, the header (with the overlay bit) and, for a complex surface, a record from the pool's
//      tail (surfaceRecordAllocation.hlsli). Motion and identity stay the evaluation's.
// The stored emission is folded (N8): the composed surface keeps the part the overlay leaves uncovered, (1 - coverage).
//
// Another source (a Field source: terrain) joins with plans of its own source id and a sample of its own; the pass's decode,
// compose, refit and store are the same.

#include "ORGModuleServices/Modules/orgModuleAbi.hlsli"
#include "MaterialsShaders/include/materialOverlayRootConstants.h"

#define MATERIALS_OVERLAY_GROUP 8
// The composed form: a stored surface's 4 closures and the overlay's slab, and the Mix nodes a plan may append.
#define MATERIALS_COMPOSE_MAX_SINKS 3 // Materials/ComposePlans.h kComposeMaxSinks
#define MATERIALS_FORM_MAX_CLOSURES 5
#define MATERIALS_FORM_MAX_SINKS MATERIALS_COMPOSE_MAX_SINKS
#define MATERIALS_COMPOSE_SOURCE_SCREEN 0u // kComposeSourceScreen

#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"

uint MaterialsComposePoolLoad(uint address)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordPool)];
    return pool[address];
}
void MaterialsComposePoolStore(uint address, uint value)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordPool)];
    pool[address] = value;
}
#define MATERIALS_RECORD_POOL_LOAD(address) MaterialsComposePoolLoad(address)
#define MATERIALS_RECORD_POOL_STORE(address, value) MaterialsComposePoolStore(address, value)

#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/surfaceFit.hlsli"
#include "MaterialsShaders/include/surfaceCompose.hlsli"
#include "MaterialsShaders/include/surfaceRecordAllocation.hlsli"
#include "MaterialsShaders/include/overlayLayers.hlsli"

// The key's flags of a decoded tree (Materials/ComposePlans.h ComposeKeyOf): the closure count, the header's extra bases, the
// operator, and per closure its medium and glint bits and its basis label, the rank of its normal among the tree's distinct normals
// in closure order (exact equality: the decoder gives closures on one basis the same normal).
uint MaterialsComposeKeyFlags(MaterialsTree t, uint header, uint op)
{
    uint flags = t.count | (MaterialsHeaderExtraBases(header) << 3) | ((op & 1u) << 5);
    uint fresh = 0u; // closures whose normal no earlier closure has
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        bool seen = false;
        [unroll]
        for (uint j = 0; j < i; ++j)
        {
            seen = seen || all(t.closures[j].normal == t.closures[i].normal);
        }
        fresh |= i < t.count && !seen ? 1u << i : 0u;
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        uint firstWith = i;
        [unroll]
        for (int j = (int)i - 1; j >= 0; --j)
        {
            firstWith = all(t.closures[j].normal == t.closures[i].normal) ? (uint)j : firstWith;
        }
        const uint label = countbits(fresh & ((1u << firstWith) - 1u));
        const uint medium = (t.closures[i].flags & MATERIALS_CLOSURE_MEDIUM) != 0u ? 1u : 0u;
        const uint glint = (t.closures[i].flags & MATERIALS_CLOSURE_GLINT) != 0u ? 2u : 0u;
        flags |= i < t.count ? (medium | glint | (min(label, 3u) << 2)) << (6u + 4u * i) : 0u;
    }
    return flags;
}

// The plan for (shape, flags, source): its first op and op count; false when the table has none.
bool MaterialsComposeFindPlan(uint shape, uint flags, uint source, out uint first, out uint count)
{
    first = 0u;
    count = 0u;
    StructuredBuffer<uint> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::ComposePlans)];
    const uint entries = table[0];
    [loop]
    for (uint e = 0; e < entries; ++e)
    {
        const uint at = 4u + 4u * e;
        if (table[at] == shape && table[at + 1u] == flags && table[at + 2u] == source)
        {
            const uint ops = table[at + 3u];
            first = ops & 0xFFFFu;
            count = ops >> 16;
            return true;
        }
    }
    return false;
}

// Whether a canonical tree is within a budget (SlabFit.h CountFit: closures, covers, the record's bytes).
bool MaterialsComposeWithinBudget(MaterialsTree t, uint closures, uint covers, uint recordBytes)
{
    const uint n = t.count;
    if (n > closures)
    {
        return false;
    }
    uint inTop;
    uint beneath;
    MaterialsTreeLayerMasks(t, MaterialsTreeInterfaces(t), inTop, beneath);
    if (countbits(inTop & ((1u << n) - 1u)) > covers)
    {
        return false;
    }
    const MaterialsClosure first = t.closures[0];
    if (n == 1u && first.kind == 0u && (first.flags & MATERIALS_CLOSURE_GLINT) == 0u)
    {
        return true; // the simple pixel, or one Slab's 20 bytes, under every budget's cap
    }
    uint bytes = 4u * n;
    uint distinct = 0u;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if (i >= n)
        {
            continue;
        }
        const MaterialsClosure c = t.closures[i];
        bytes += c.kind == 1u ? 8u : (MaterialsKindIsRegistered(c.kind) ? 32u : 16u);
        bytes += (c.flags & MATERIALS_CLOSURE_GLINT) != 0u && c.kind != 1u ? 16u : 0u;
        bool earlier = false;
        [unroll]
        for (uint j = 0; j < MATERIALS_TREE_CLOSURES; ++j)
        {
            earlier = earlier || (j < i && dot(normalize(t.closures[j].normal), normalize(c.normal)) >= 1.0f - 1.0e-6f);
        }
        distinct += earlier ? 0u : 1u;
    }
    bytes += 4u * (max(distinct, 1u) - 1u);
    return bytes <= recordBytes;
}

// The record words MaterialsEncodeTree writes for a tree, at most (extra bases counted at their cap).
uint MaterialsComposeRecordWords(MaterialsTree t)
{
    uint words = t.count + MATERIALS_RECORD_MAX_EXTRA_BASES;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if (i < t.count)
        {
            const MaterialsClosure c = t.closures[i];
            words += MaterialsRecordPayloadWords(c.kind);
            words += (c.flags & MATERIALS_CLOSURE_GLINT) != 0u ? MATERIALS_RECORD_GLINT_WORDS : 0u;
        }
    }
    return words;
}

// Whether the encoder stores a tree as the simple pixel (surfaceRecord.hlsli MaterialsEncodeTree).
bool MaterialsComposeSimple(MaterialsTree t)
{
    const MaterialsClosure first = t.closures[0];
    const float3 f90Error = abs(first.f90 - MaterialsF90FromF0(first.f0));
    return t.count == 0u || (t.count == 1u && first.kind == 0u && (first.flags & MATERIALS_CLOSURE_GLINT) == 0u &&
        max(f90Error.x, max(f90Error.y, f90Error.z)) <= 1.0e-6f);
}

// The slab composed over a stored tree of at most 3 closures, built as a canonical tree directly: what
// MaterialsTreeFromForm(MaterialsComposeOverlay(MaterialsFormFromTree(t), slab, ...)) gives, with every index a constant, so the
// tree stays in registers (the form's node ids are run-time values here, which put its arrays in local memory). MixOver: the
// stored closures first (weights times 1 - w), the slab last (w), a Mix over both. LayerOver: the slab first (the top, weight w,
// its crossing the thickness), the stored closures beneath (weights unchanged), a Layer over both.
MaterialsTree MaterialsComposeTree(MaterialsTree t, MaterialsClosure slab, uint op, float w, float thickness)
{
    const uint n = t.count;
    MaterialsTree r = MaterialsTreeEmpty();
    r.count = n + 1u;
    r.emission = t.emission * (1.0f - w);
    r.overlay = true;
    if (op == MATERIALS_OVERLAY_MIX_OVER)
    {
        r.splits = t.splits;
        r.layers = t.layers;
        r.splitAt = t.splitAt;
        [unroll]
        for (uint k = 0; k < MATERIALS_TREE_SLOTS; ++k)
        {
            r.weight[k] = t.weight[k] * (1.0f - w);
        }
        [unroll]
        for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
        {
            const bool at = i == n;
            r.closures[i] = t.closures[i];
            if (at)
            {
                r.closures[i] = slab;
            }
            r.glintWords[i] = at ? uint4(0u, 0u, 0u, 0u) : t.glintWords[i];
            r.glintStrength[i] = at ? 1.0f : t.glintStrength[i];
            r.weight[i] = at ? w : r.weight[i];
        }
        [unroll]
        for (uint hi = 1; hi < MATERIALS_TREE_CLOSURES; ++hi)
        {
            r.weight[MaterialsTreeSlot(0u, hi)] = hi == n ? 1.0f : r.weight[MaterialsTreeSlot(0u, hi)];
        }
        MaterialsTreeSetSplit(r, 0u, n, n - 1u, false);
        r.coverage = lerp(t.coverage, 1.0f, w);
        r.occupied = t.occupied * (1.0f - w);
        r.occlusion = lerp(t.occlusion, 1.0f, w);
        return r;
    }
    slab.crossing = max(thickness, 0.0f);
    r.closures[0] = slab;
    r.weight[0] = w;
    // The stored closures and ranges, one place up: closure i to i + 1, range [lo, hi] to [lo + 1, hi + 1].
    [unroll]
    for (uint i = 0; i + 1u < MATERIALS_TREE_CLOSURES; ++i)
    {
        r.closures[i + 1u] = t.closures[i];
        r.glintWords[i + 1u] = t.glintWords[i];
        r.glintStrength[i + 1u] = t.glintStrength[i];
    }
    [unroll]
    for (uint lo = 0; lo + 1u < MATERIALS_TREE_CLOSURES; ++lo)
    {
        [unroll]
        for (uint hi = lo; hi + 1u < MATERIALS_TREE_CLOSURES; ++hi)
        {
            r.weight[MaterialsTreeSlot(lo + 1u, hi + 1u)] = t.weight[MaterialsTreeSlot(lo, hi)];
            if (lo < hi && MaterialsTreeExists(t, lo, hi))
            {
                MaterialsTreeSetSplit(r, lo + 1u, hi + 1u, MaterialsTreeSplitAt(t, lo, hi) + 1u, MaterialsTreeIsLayer(t, lo, hi));
            }
        }
    }
    [unroll]
    for (uint hi = 1; hi < MATERIALS_TREE_CLOSURES; ++hi)
    {
        r.weight[MaterialsTreeSlot(0u, hi)] = hi == n ? 1.0f : r.weight[MaterialsTreeSlot(0u, hi)];
    }
    MaterialsTreeSetSplit(r, 0u, n, 0u, true);
    // A Layer of top t (the slab, weighted w: C = w, U = 0) over bottom b: C = Ct + Cb (1 - Ct), U = Ub (1 - Ct).
    r.coverage = w + t.coverage * (1.0f - w);
    r.occupied = t.occupied * (1.0f - w);
    r.occlusion = t.occlusion;
    return r;
}

// The composed tree of a pixel; false: the pixel keeps its surface.
bool MaterialsComposePixel(uint2 pixel, out MaterialsTree composed)
{
    composed = MaterialsTreeEmpty();
    MaterialsOverlayLayerPixel layer;
    if (!MaterialsOverlayLayerAt(pixel, layer) || !(layer.coverage > 0.0f))
    {
        return false; // no overlay, or the w = 0 endpoint (the program alone)
    }
    RWTexture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::SlabHeader)];
    const uint header = headers[pixel];
    if (header == 0u || (header & MATERIALS_HEADER_DOMAIN) != 0u)
    {
        return false; // background, or a contributor's own BSDF
    }
    RWTexture2D<float4> baseColor = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::BaseColorOpacity)];
    RWTexture2D<float4> normal = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::NormalRoughness)];
    RWTexture2D<float4> specular = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::SpecularAo)];
    RWTexture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::Emissive)];
    RWTexture2D<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordOffset)];
    const bool complexPixel = (header & MATERIALS_HEADER_SIMPLE) == 0u;
    const uint offset = complexPixel ? offsets[pixel] : 0u;
    const float4 nr = normal[pixel];
    const MaterialsTree stored = MaterialsDecodeTree(header, baseColor[pixel], nr, specular[pixel], emissive[pixel], offset);
    if (stored.count == 0u)
    {
        return false;
    }

    // The overlay's slab: its normal as accumulated, or the surface's guide normal where it has none.
    MaterialsClosure slab = layer.slab;
    slab.normal = dot(slab.normal, slab.normal) > 0.0f ? slab.normal : normalize(nr.xyz);
    const uint op = layer.op == MATERIALS_OVERLAY_LAYER_OVER ? MATERIALS_OVERLAY_LAYER_OVER : MATERIALS_OVERLAY_MIX_OVER;
    const float w = saturate(layer.coverage);

    // The MixOver w = 1 endpoint: the slab alone.
    if (op == MATERIALS_OVERLAY_MIX_OVER && w >= 1.0f)
    {
        composed.count = 1u;
        composed.closures[0] = slab;
        composed.weight[0] = 1.0f;
        composed.overlay = true;
        return true;
    }

    StructuredBuffer<uint> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::ComposePlans)];
    // Within the high budget as composed: the tree, in registers.
    if (stored.count < MATERIALS_TREE_CLOSURES)
    {
        composed = MaterialsComposeTree(stored, slab, op, w, layer.thickness);
        if (MaterialsComposeWithinBudget(composed, table[1], table[2], table[3]))
        {
            return true;
        }
    }

    // Over budget: the stored shape's plan refits the composed form (node ids from the plan); none, and the pixel keeps its surface.
    uint first;
    uint count;
    const uint shape = complexPixel ? MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(offset, 0u)) : 0u;
    if (!complexPixel || !MaterialsComposeFindPlan(shape, MaterialsComposeKeyFlags(stored, header, op), MATERIALS_COMPOSE_SOURCE_SCREEN, first, count))
    {
        return false;
    }
    MaterialsForm source = MaterialsFormEmpty();
    source.closures[0] = slab;
    source.weight[0] = 1.0f;
    source.alive[0] = true;
    source.closureCount = 1u;
    source.nodeCount = 1u;
    source.root = 0;
    MaterialsForm f = MaterialsComposeOverlay(MaterialsFormFromTree(stored), source, op, w, layer.thickness);
    f.emission = stored.emission * (1.0f - w);
    [loop]
    for (uint k = 0; k < count; ++k)
    {
        MaterialsFitApplyOp(f, table[first + k]);
    }
    if (MaterialsFormAliveClosures(f) > MATERIALS_TREE_CLOSURES)
    {
        return false;
    }
    composed = MaterialsTreeFromForm(f);
    return composed.count > 0u;
}

[shader("compute")]
[numthreads(MATERIALS_OVERLAY_GROUP, MATERIALS_OVERLAY_GROUP, 1)]
void ComposeOverlayCS(uint3 id : SV_DispatchThreadID)
{
    const uint2 pixel = id.xy;
    Texture2D<uint4> overlay = ResourceDescriptorHeap[MATERIALS_OVERLAY_TARGET];
    uint width;
    uint height;
    overlay.GetDimensions(width, height);
    if (pixel.x * 2u >= width || pixel.y * 2u >= height)
    {
        return;
    }
    MaterialsTree tree;
    const bool compose = MaterialsComposePixel(pixel, tree);
    if (!compose)
    {
        return;
    }
    // A complex result takes a record from the pool's tail; the wave's composing lanes allocate together.
    const bool complexResult = !MaterialsComposeSimple(tree);
    uint offset;
    const bool hasRecord = MaterialSurfaceAllocateRecord(complexResult, complexResult ? MaterialsComposeRecordWords(tree) : 0u, offset);
    if (complexResult && !hasRecord)
    {
        tree = MaterialsTreeSimpleProjection(tree);
    }
    const MaterialsEncodedSurface encoded = MaterialsEncodeTree(tree, offset);
    RWTexture2D<float4> baseColor = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::BaseColorOpacity)];
    RWTexture2D<float4> normal = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::NormalRoughness)];
    RWTexture2D<float4> specular = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::SpecularAo)];
    RWTexture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::Emissive)];
    RWTexture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::SlabHeader)];
    baseColor[pixel] = encoded.baseColorOpacity;
    normal[pixel] = encoded.normalRoughness;
    specular[pixel] = encoded.specularAo;
    emissive[pixel] = encoded.emissive;
    headers[pixel] = encoded.header;
    if (encoded.recordWords > 0u)
    {
        RWTexture2D<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordOffset)];
        offsets[pixel] = offset;
    }
}
