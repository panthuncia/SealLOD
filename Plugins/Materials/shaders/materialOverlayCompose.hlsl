// The compose pass (Materials_Overhaul_Plan.md §7, OP7.6; Materials_Blend_Approach_Study.md R1-R3; MaterialEvaluation.h
// Stage::Compose and Stage::ComposeForm): the host's overlay sources (Materials/OverlaySources.h: the terrain) composed over the
// stored surface of the objects that opt in, after material evaluation, one pass for every program. (OP7.5's screen overlay for
// decals went in OP7.6, Materials_Decal_Review.md.)
//
// It runs over the compose lists (include/composeList.hlsli), not the render extent:
//   ComposeFieldCS   the field region: the pixels the classification lists (their row opted into a Field source). In registers.
//   ComposeFormCS    the form region (Stage::ComposeForm, its own dispatch so the tree path's registers are its own, W57): the
//                    pixels ComposeFieldCS could not compose in registers, composed again from the start with the plans.
//
// Each pixel:
//   1. finds its object's overlay record (by its stable scene id, the host's MaterialsHostComposeObject), and takes the source's
//      weight from the record's policy within the source's near limit (include/materialOverlay.hlsli MaterialsOverlayWeightAt; the
//      host's MaterialsHostComposeQuery fetches the pixel's surface for it); weight 0: nothing more is read;
//   2. decodes its stored surface (MaterialsDecodeTree: the guide targets, header and record); background and domain pixels keep
//      theirs. A pixel whose composed tree would exceed the registers' budget goes to the form region here, before step 3;
//   3. evaluates the source's surface (MaterialsOverlaySourceAt) and composes it over the tree, MixOver or LayerOver at its weight
//      (the endpoints are branches: weight 0 leaves the pixel, MixOver at 1 stores the source alone): in registers
//      (MaterialsComposeTree) when the composed tree is within the high budget; otherwise, in the form pass, the stored shape's
//      plan for that source refits the composed form (Materials/ComposePlans.h, found by the shape's key and the source's id in
//      the plan table, ops run by MaterialsFitApplyOp). A shape with no plan keeps its surface;
//   4. stores it again: the guide targets, the header (with the overlay bit) and, for a complex surface, a record from the pool's
//      tail (surfaceRecordAllocation.hlsli). Motion and identity stay the evaluation's.
// The stored emission is folded (N8): the composed surface keeps the part the source leaves uncovered, (1 - w).
//
// Compiled with MATERIALS_COMPOSE_FIELD and the host's defines (FieldComposeDefines): its compose hooks
// (MaterialsHost/materials_compose.hlsli, named by MATERIALS_COMPOSE_HOST_FILE, beside the program host,
// MATERIALS_PROGRAM_HOST_FILE, and its overlay dispatch, MATERIALS_OVERLAY_DISPATCH):
//   bool MaterialsHostComposeObject(uint2 pixel, out uint2 stableSceneId, out float linearDepth)
//                     the pixel's object and view depth, without a fetch; false: a pixel the host does not compose
//   bool MaterialsHostComposeQuery(uint2 pixel, out MaterialsOverlayQuery q)
//                     the pixel's surface for a source: world position, gradients, view-facing normal, view, depth
// and, optional (the host defines MATERIALS_HOST_COMPOSE_LIT_AT):
//   void MaterialsHostComposeLitAt(uint2 pixel, MaterialsOverlayQuery q, float viewDistance)
//                     a composed pixel whose record asks to be lit at the source (kOverlayFlagLightAtSource, the view-depth
//                     policy): the point `viewDistance` from the sample toward the viewer, where the view ray meets the source's
//                     surface (OP7.6b, R5: the host lights it there)

#include "ORGModuleServices/Modules/orgModuleAbi.hlsli"
#include "MaterialsShaders/include/materialOverlayRootConstants.h"

// The composed form: a stored surface's 4 closures and a one-closure source, and the Mix nodes a plan may append.
#define MATERIALS_COMPOSE_MAX_SINKS 3 // Materials/ComposePlans.h kComposeMaxSinks
#define MATERIALS_FORM_MAX_CLOSURES 5
#define MATERIALS_FORM_MAX_SINKS MATERIALS_COMPOSE_MAX_SINKS
#if !defined(MATERIALS_COMPOSE_FIELD) || !MATERIALS_COMPOSE_FIELD
#error materialOverlayCompose.hlsl needs the host's Field defines (FieldComposeDefines)
#endif
#ifndef MATERIALS_COMPOSE_FORM
#define MATERIALS_COMPOSE_FORM 0 // 1: the form pass (ComposeFormCS)
#endif

#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIALS_COMPOSE_HOST_FILE

uint MaterialsComposePoolLoad(uint address)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::RecordPool)];
    return pool[address];
}
void MaterialsComposePoolStore(uint address, uint value)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::RecordPool)];
    pool[address] = value;
}
#define MATERIALS_RECORD_POOL_LOAD(address) MaterialsComposePoolLoad(address)
#define MATERIALS_RECORD_POOL_STORE(address, value) MaterialsComposePoolStore(address, value)

#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/surfaceFit.hlsli"
#include "MaterialsShaders/include/surfaceCompose.hlsli"
#include "MaterialsShaders/include/surfaceRecordAllocation.hlsli"
#include "MaterialsShaders/include/composeList.hlsli"
#include "MaterialsShaders/include/materialOverlay.hlsli"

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

// The plan for (shape, flags, source, extension table): its first op and op count; false when the table has none. Entries are 5
// words (ComposePlans.h kComposeEntryWords).
bool MaterialsComposeFindPlan(uint shape, uint flags, uint source, uint extensionTable, out uint first, out uint count)
{
    first = 0u;
    count = 0u;
    StructuredBuffer<uint> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::ComposePlans)];
    const uint entries = table[0];
    [loop]
    for (uint e = 0; e < entries; ++e)
    {
        const uint at = 4u + 5u * e;
        if (table[at] == shape && table[at + 1u] == flags && table[at + 2u] == source && table[at + 4u] == extensionTable)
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
    if (n == 1u && first.kind == 0u && MaterialsClosureExtensionList(first) == 0u)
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
        bytes += 4u * MaterialsRecordPayloadWords(c.kind);
        const uint list = MaterialsClosureExtensionList(c);
        [unroll]
        for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
        {
            bytes += k < MaterialsExtensionListCount(list) ? 16u * MaterialsExtensionUnits(MaterialsExtensionListKind(list, k)) : 0u;
        }
        bool earlier = false;
        [unroll]
        for (uint j = 0; j < MATERIALS_TREE_CLOSURES; ++j)
        {
            earlier = earlier || (j < i && dot(normalize(t.closures[j].normal), normalize(c.normal)) >= 1.0f - 1.0e-6f);
        }
        distinct += earlier ? 0u : 1u;
    }
    bytes += 4u * (max(distinct, 1u) - 1u);
    bytes += MaterialsTreeExtensionTable(t) != 0u ? 4u : 0u;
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
            const uint list = MaterialsClosureExtensionList(c);
            [unroll]
            for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
            {
                words += k < MaterialsExtensionListCount(list) ? 4u * MaterialsExtensionUnits(MaterialsExtensionListKind(list, k)) : 0u;
            }
        }
    }
    return words + (MaterialsTreeExtensionTable(t) != 0u ? 1u : 0u);
}

// Whether the encoder stores a tree as the simple pixel (surfaceRecord.hlsli MaterialsEncodeTree).
bool MaterialsComposeSimple(MaterialsTree t)
{
    const MaterialsClosure first = t.closures[0];
    const float3 f90Error = abs(first.f90 - MaterialsF90FromF0(first.f0));
    return t.count == 0u || (t.count == 1u && first.kind == 0u && MaterialsClosureExtensionList(first) == 0u &&
        max(f90Error.x, max(f90Error.y, f90Error.z)) <= 1.0e-6f);
}

// A source's tree composed over a stored tree, as a canonical tree in registers: what
// MaterialsTreeFromForm(MaterialsComposeOverlay(MaterialsFormFromTree(t), MaterialsFormFromTree(s), ...)) gives, every index a
// constant (the form's node ids are run-time values, which put its arrays in local memory). t.count + s.count must be at most
// MATERIALS_TREE_CLOSURES. MixOver: the stored subtree first (its weights times 1 - w), the source's last (times w), a Mix over
// both. LayerOver: the source's subtree first (the top, its weights times w, its closures crossing the thickness), the stored
// beneath (weights unchanged), a Layer over both. A source's own coverage, occupancy and occlusion enter as
// MaterialsComposeOverlay's (a one-slab source: 1, 0, 1).
MaterialsTree MaterialsComposeTree(MaterialsTree t, MaterialsTree s, uint op, float w, float thickness)
{
    const bool mix = op == MATERIALS_OVERLAY_MIX_OVER;
    const uint n = t.count;
    const uint m = s.count;
    const uint tAt = mix ? 0u : m; // where each subtree's closures start
    const uint sAt = mix ? n : 0u;
    const float tScale = mix ? 1.0f - w : 1.0f;
    MaterialsTree r = MaterialsTreeEmpty();
    r.count = n + m;
    r.emission = t.emission * (1.0f - w);
    r.overlay = true;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        [unroll]
        for (uint j = 0; j <= i; ++j)
        {
            if (j < n && i == j + tAt)
            {
                r.closures[i] = t.closures[j];
                r.extensionWords[i] = t.extensionWords[j];
                r.extensionStrength[i] = t.extensionStrength[j];
            }
            if (j < m && i == j + sAt)
            {
                MaterialsClosure c = s.closures[j];
                c.crossing = mix ? c.crossing : max(thickness, 0.0f);
                r.closures[i] = c;
                r.extensionWords[i] = s.extensionWords[j];
                r.extensionStrength[i] = s.extensionStrength[j];
            }
        }
    }
    // The subtrees' ranges and weights, moved to where their closures start.
    [unroll]
    for (uint lo = 0; lo < MATERIALS_TREE_CLOSURES; ++lo)
    {
        [unroll]
        for (uint hi = lo; hi < MATERIALS_TREE_CLOSURES; ++hi)
        {
            [unroll]
            for (uint shift = 0; shift + hi < MATERIALS_TREE_CLOSURES; ++shift)
            {
                if (hi < n && shift == tAt)
                {
                    r.weight[MaterialsTreeSlot(lo + shift, hi + shift)] = t.weight[MaterialsTreeSlot(lo, hi)] * tScale;
                    if (lo < hi && MaterialsTreeExists(t, lo, hi))
                    {
                        MaterialsTreeSetSplit(r, lo + shift, hi + shift, MaterialsTreeSplitAt(t, lo, hi) + shift, MaterialsTreeIsLayer(t, lo, hi));
                    }
                }
                if (hi < m && shift == sAt)
                {
                    r.weight[MaterialsTreeSlot(lo + shift, hi + shift)] = s.weight[MaterialsTreeSlot(lo, hi)] * w;
                    if (lo < hi && MaterialsTreeExists(s, lo, hi))
                    {
                        MaterialsTreeSetSplit(r, lo + shift, hi + shift, MaterialsTreeSplitAt(s, lo, hi) + shift, MaterialsTreeIsLayer(s, lo, hi));
                    }
                }
            }
        }
    }
    // The root over both.
    [unroll]
    for (uint hi = 1; hi < MATERIALS_TREE_CLOSURES; ++hi)
    {
        r.weight[MaterialsTreeSlot(0u, hi)] = hi == n + m - 1u ? 1.0f : r.weight[MaterialsTreeSlot(0u, hi)];
    }
    MaterialsTreeSetSplit(r, 0u, n + m - 1u, mix ? n - 1u : m - 1u, !mix);
    if (mix)
    {
        r.coverage = lerp(t.coverage, s.coverage, w);
        r.occupied = lerp(t.occupied, s.occupied, w);
        r.occlusion = lerp(t.occlusion, s.occlusion, w);
    }
    else
    {
        // A Layer of top t (the source, weighted w: C = w Cs, U = w Us) over bottom b: C = Ct + Cb (1 - Ct),
        // U = Ut (1 - Cb) + Ub (1 - Ct) + Ut Ub.
        const float ct = s.coverage * w;
        const float3 ut = s.occupied * w;
        r.coverage = ct + t.coverage * (1.0f - ct);
        r.occupied = ut * (1.0f - t.coverage) + t.occupied * (1.0f - ct) + ut * t.occupied;
        r.occlusion = t.occlusion;
    }
    return r;
}

// A pixel's stored surface.
struct MaterialsComposeStored
{
    MaterialsTree tree;
    uint header;
    bool complexPixel;
    uint offset;
    float3 guideNormal;
};

bool MaterialsComposeLoad(uint2 pixel, out MaterialsComposeStored stored)
{
    stored = (MaterialsComposeStored)0;
    stored.tree = MaterialsTreeEmpty();
    RWTexture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::SlabHeader)];
    const uint header = headers[pixel];
    if (header == 0u || (header & MATERIALS_HEADER_DOMAIN) != 0u)
    {
        return false; // background, or a contributor's own BSDF
    }
    RWTexture2D<float4> baseColor = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::BaseColorOpacity)];
    RWTexture2D<float4> normal = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::NormalRoughness)];
    RWTexture2D<float4> specular = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::SpecularAo)];
    RWTexture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Emissive)];
    RWTexture2D<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::RecordOffset)];
    stored.header = header;
    stored.complexPixel = (header & MATERIALS_HEADER_SIMPLE) == 0u;
    stored.offset = stored.complexPixel ? offsets[pixel] : 0u;
    const float4 nr = normal[pixel];
    stored.guideNormal = normalize(nr.xyz);
    stored.tree = MaterialsDecodeTree(header, baseColor[pixel], nr, specular[pixel], emissive[pixel], stored.offset);
    return stored.tree.count > 0u;
}

// One source over the stored tree (`current` on entry). In registers when the composed tree is within the high budget; else,
// with `allowForm`, the stored shape's plan for `source`. Returns 1 composed, 0 left as it is (the
// w = 0 endpoint, no plan), 2 the form path is needed and not allowed.
uint MaterialsComposeSource(inout MaterialsTree current, MaterialsComposeStored stored, MaterialsTree s, uint op, float w,
    float thickness, uint source, bool allowForm)
{
    w = saturate(w);
    if (!(w > 0.0f) || s.count == 0u)
    {
        return 0u;
    }
    // The MixOver w = 1 endpoint: the source alone.
    if (op == MATERIALS_OVERLAY_MIX_OVER && w >= 1.0f)
    {
        current = s;
        current.overlay = true;
        return 1u;
    }
    StructuredBuffer<uint> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::ComposePlans)];
    if (current.count + s.count <= MATERIALS_TREE_CLOSURES)
    {
        const MaterialsTree composed = MaterialsComposeTree(current, s, op, w, thickness);
        if (MaterialsComposeWithinBudget(composed, table[1], table[2], table[3]))
        {
            current = composed;
            return 1u;
        }
    }
    // Over budget: the stored shape's plan refits the composed form (node ids from the plan); none, and the pixel keeps its tree.
    if (!stored.complexPixel || s.count != 1u)
    {
        return 0u;
    }
    if (!allowForm)
    {
        return 2u;
    }
#if MATERIALS_COMPOSE_FORM
    uint first;
    uint count;
    const uint shape = MATERIALS_RECORD_POOL_LOAD(MaterialsRecordAddress(stored.offset, 0u));
    if (!MaterialsComposeFindPlan(shape, MaterialsComposeKeyFlags(current, stored.header, op), source, MaterialsTreeExtensionTable(current), first, count))
    {
        return 0u;
    }
    MaterialsForm sourceForm = MaterialsFormEmpty();
    sourceForm.closures[0] = s.closures[0];
    sourceForm.weight[0] = 1.0f;
    sourceForm.alive[0] = true;
    sourceForm.closureCount = 1u;
    sourceForm.nodeCount = 1u;
    sourceForm.root = 0;
    MaterialsForm f = MaterialsComposeOverlay(MaterialsFormFromTree(current), sourceForm, op, w, thickness);
    f.emission = current.emission * (1.0f - w);
    [loop]
    for (uint k = 0; k < count; ++k)
    {
        MaterialsFitApplyOp(f, table[first + k]);
    }
    if (MaterialsFormAliveClosures(f) > MATERIALS_TREE_CLOSURES)
    {
        return 0u;
    }
    const MaterialsTree composed = MaterialsTreeFromForm(f);
    if (composed.count == 0u)
    {
        return 0u;
    }
    current = composed;
    return 1u;
#else
    return 0u;
#endif
}

// Whether a one-closure source at weight `w` over the stored tree needs the form path: the composed tree would be over the high
// budget's closures, and the stored pixel has a shape a plan may refit. The tree pass sends such a pixel to the form pass before
// it evaluates the source's surface.
bool MaterialsComposeNeedsForm(MaterialsComposeStored stored, uint op, float w)
{
    if (!stored.complexPixel || !(w > 0.0f) || (op == MATERIALS_OVERLAY_MIX_OVER && w >= 1.0f))
    {
        return false;
    }
    StructuredBuffer<uint> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::ComposePlans)];
    return stored.tree.count + 1u > min(uint(MATERIALS_TREE_CLOSURES), table[1]);
}

// The pixel's Field source's weight: its object's record, its query and the weight (above 0); false: none composes here. The
// source's surface is evaluated after, only for a pixel that composes it.
bool MaterialsComposeFieldWeight(uint2 pixel, out MaterialsOverlayRecord r, out MaterialsOverlayQuery q, out float w, out uint op,
    out float policyDistance)
{
    r = (MaterialsOverlayRecord)0;
    q = (MaterialsOverlayQuery)0;
    w = 0.0f;
    op = 0u;
    policyDistance = 0.0f;
    uint2 stableSceneId;
    float linearDepth;
    if (!MaterialsHostComposeObject(pixel, stableSceneId, linearDepth) || !MaterialsOverlayFindRecord(stableSceneId, r))
    {
        return false;
    }
    if (!(linearDepth <= MaterialsOverlayNearLimit(r.sourceId)))
    {
        return false; // beyond the source's near limit, or no such source: before the fetch
    }
    return MaterialsHostComposeQuery(pixel, q) && MaterialsOverlayWeightAt(r, q, w, op, policyDistance);
}

// A pixel's Field source over its stored surface. Returns 1 composed (`composed`), 0 left as it is, 2 the form path is needed
// and not allowed (the source's surface is then not evaluated).
uint MaterialsComposePixel(uint2 pixel, bool allowForm, out MaterialsTree composed)
{
    composed = MaterialsTreeEmpty();
    MaterialsOverlayRecord r;
    MaterialsOverlayQuery q;
    float w = 0.0f;
    uint op = 0u;
    float policyDistance = 0.0f;
    if (!MaterialsComposeFieldWeight(pixel, r, q, w, op, policyDistance))
    {
        return 0u;
    }
    MaterialsComposeStored stored;
    if (!MaterialsComposeLoad(pixel, stored))
    {
        return 0u;
    }
    // Over the registers' budget: the form pass, before the source's surface is evaluated here.
    if (!allowForm && MaterialsComposeNeedsForm(stored, op, saturate(w)))
    {
        return 2u;
    }
    MaterialsTree s;
    if (!MaterialsOverlaySourceAt(r, q, s))
    {
        return 0u;
    }
    MaterialsTree current = stored.tree;
    const uint result = MaterialsComposeSource(current, stored, s, op, w, r.thickness, r.sourceId, allowForm);
    composed = current;
#if defined(MATERIALS_HOST_COMPOSE_LIT_AT)
    if (result == 1u && (r.flags & MATERIALS_OVERLAY_FLAG_LIGHT_AT_SOURCE) != 0u && r.policy == MATERIALS_OVERLAY_POLICY_VIEW_DEPTH)
    {
        MaterialsHostComposeLitAt(pixel, q, max(policyDistance, 0.0f));
    }
#endif
    return result;
}

// Stores a composed tree at the pixel. A complex result takes a record from the pool's tail; the wave's storing lanes allocate
// together.
void MaterialsComposeStore(uint2 pixel, bool store, MaterialsTree tree)
{
    const bool complexResult = store && !MaterialsComposeSimple(tree);
    uint offset;
    const bool hasRecord = MaterialSurfaceAllocateRecord(complexResult, complexResult ? MaterialsComposeRecordWords(tree) : 0u, offset);
    if (!store)
    {
        return;
    }
    if (complexResult && !hasRecord)
    {
        tree = MaterialsTreeSimpleProjection(tree);
    }
    const MaterialsEncodedSurface encoded = MaterialsEncodeTree(tree, offset);
    RWTexture2D<float4> baseColor = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::BaseColorOpacity)];
    RWTexture2D<float4> normal = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::NormalRoughness)];
    RWTexture2D<float4> specular = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::SpecularAo)];
    RWTexture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Emissive)];
    RWTexture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::SlabHeader)];
    baseColor[pixel] = encoded.baseColorOpacity;
    normal[pixel] = encoded.normalRoughness;
    specular[pixel] = encoded.specularAo;
    emissive[pixel] = encoded.emissive;
    headers[pixel] = encoded.header;
    if (encoded.recordWords > 0u)
    {
        RWTexture2D<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::RecordOffset)];
        offsets[pixel] = offset;
    }
}

// A list entry of the dispatch's region (the command's constant 0; constant 1 its count); false past the count.
bool MaterialsComposeEntry(uint index, out uint entry)
{
    entry = 0u;
    RWStructuredBuffer<uint> list = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::ComposeList)];
    const uint capacity = MaterialsComposeListCapacity(list);
    if (index >= min(IndirectCommandSignatureRootConstant1, capacity))
    {
        return false;
    }
    entry = list[IndirectCommandSignatureRootConstant0 * capacity + index];
    return true;
}

#if !MATERIALS_COMPOSE_FORM
// The tree pass: a pixel the registers cannot hold goes to the form region.
[shader("compute")]
[numthreads(MATERIALS_COMPOSE_LIST_GROUP, 1, 1)]
void ComposeFieldCS(uint3 id : SV_DispatchThreadID)
{
    uint entry;
    const bool listed = MaterialsComposeEntry(id.x, entry);
    const uint2 pixel = MaterialsComposeUnpackPixel(entry);
    MaterialsTree tree = MaterialsTreeEmpty();
    const uint result = listed ? MaterialsComposePixel(pixel, false, tree) : 0u;
    if (result == 2u)
    {
        RWStructuredBuffer<uint> formCommands = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::ComposeFormCommands)];
        MaterialsComposeAppend(formCommands, 0u, MATERIALS_COMPOSE_LIST_FORM, entry);
    }
    MaterialsComposeStore(pixel, result == 1u, tree);
}
#else
// The form pass's occupancy cap (D150, Materials_Cutover.md W210). The plan's ops index the form by run-time node ids, so the
// form lives in local memory, and the op loop inlines every op and every registered kind's dispatch: the kernel's local memory
// (its arrays and the driver's spills) is large, and a driver reserves it for every thread it can keep resident when the pipeline
// launches, whether or not a thread runs. On the RTX 5070 Laptop (driver 621.14) OP10.6's SUBSURFACE kind tipped that reservation
// over what the driver could provide: the first ExecuteIndirect of the pipeline removed the device, with no thread executing
// (an opaque early return still did), no page fault and no breadcrumb. Reserving MATERIALS_COMPOSE_FORM_OCCUPANCY_WORDS of
// groupshared memory caps the groups resident per SM (the driver then also allows the kernel more registers, so it spills less),
// and the reservation shrinks with them; the form region is a few pixels, so its occupancy does not matter. The words are read and
// written only on a dispatch no host issues (a count of 0xFFFFFFFF), which keeps the compiler from dropping them.
#define MATERIALS_COMPOSE_FORM_OCCUPANCY_WORDS 4352u // 17 KiB: two groups per SM where 48 KiB is shared between them
groupshared uint MaterialsComposeFormOccupancy[MATERIALS_COMPOSE_FORM_OCCUPANCY_WORDS];

[shader("compute")]
[numthreads(MATERIALS_COMPOSE_LIST_GROUP, 1, 1)]
void ComposeFormCS(uint3 id : SV_DispatchThreadID)
{
    if (IndirectCommandSignatureRootConstant1 == 0xFFFFFFFFu)
    {
        MaterialsComposeFormOccupancy[id.x % MATERIALS_COMPOSE_FORM_OCCUPANCY_WORDS] = id.x;
        GroupMemoryBarrierWithGroupSync();
        if (MaterialsComposeFormOccupancy[(id.x + 1u) % MATERIALS_COMPOSE_FORM_OCCUPANCY_WORDS] == 0u)
        {
            return;
        }
    }
    uint entry;
    const bool listed = MaterialsComposeEntry(id.x, entry);
    MaterialsTree tree = MaterialsTreeEmpty();
    const uint2 pixel = MaterialsComposeUnpackPixel(entry);
    const uint result = listed ? MaterialsComposePixel(pixel, true, tree) : 0u;
    MaterialsComposeStore(pixel, result == 1u, tree);
}
#endif
