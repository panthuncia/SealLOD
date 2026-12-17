#ifndef MATERIALS_SURFACE_FORM_HLSLI
#define MATERIALS_SURFACE_FORM_HLSLI

// The normal form as one tree the GPU rewrites in place (docs/material/Materials_Surface_Gpu.md §2): the twin of SlabCore's
// FitTree (SlabFit.cpp). Node ids are the CPU's, so a plan's operands name the same nodes:
//   - closure i is node i (0 <= i < closureCount);
//   - split s is node closureCount + s;
//   - a Sink appends a Mix node after them.
// Every node has a parent, a side, two children (closures have none), an area weight from the root, a kind (closure, Mix,
// Layer) and an alive flag (a fit op retires nodes; ids never move). A closure's parameters are in closures[i]; its weight
// is weight[i] (closures[i].weight is not read).
//
// Capacity is compile-time: MATERIALS_FORM_MAX_CLOSURES closures, MATERIALS_FORM_MAX_SINKS appended Mix nodes. The kernel
// sizes them from its program; storage and lighting use 4 closures, layout 7's cap.

#include "MaterialsShaders/include/materialClosure.hlsli"

#ifndef MATERIALS_FORM_MAX_CLOSURES
#define MATERIALS_FORM_MAX_CLOSURES 4
#endif
#ifndef MATERIALS_FORM_MAX_SINKS
#define MATERIALS_FORM_MAX_SINKS 0
#endif
#define MATERIALS_FORM_MAX_NODES (2 * MATERIALS_FORM_MAX_CLOSURES - 1 + MATERIALS_FORM_MAX_SINKS)

#define MATERIALS_FORM_NONE (-1)
#define MATERIALS_FORM_CLOSURE (-1) // kind[] of a closure node; splits hold MATERIALS_SPLIT_MIX or MATERIALS_SPLIT_LAYER

struct MaterialsForm
{
    MaterialsClosure closures[MATERIALS_FORM_MAX_CLOSURES];
    // Closure i's extensions as storage holds them, slot k its k-th in storage order (MaterialsClosureExtensionList; the glint's
    // words are SlabEncodeGlint's), and their strengths (Materials_Fit.md §2: S' = 1 + s (S - 1)).
    uint4 extensionWords[MATERIALS_FORM_MAX_CLOSURES][MATERIALS_EXTENSION_UNITS];
    float extensionStrength[MATERIALS_FORM_MAX_CLOSURES][MATERIALS_EXTENSION_SLOTS];
    int parent[MATERIALS_FORM_MAX_NODES];
    uint side[MATERIALS_FORM_MAX_NODES];
    int child0[MATERIALS_FORM_MAX_NODES];
    int child1[MATERIALS_FORM_MAX_NODES];
    float weight[MATERIALS_FORM_MAX_NODES];
    int kind[MATERIALS_FORM_MAX_NODES];
    bool alive[MATERIALS_FORM_MAX_NODES];
    uint closureCount;
    uint nodeCount;
    int root; // MATERIALS_FORM_NONE: no closures
    // The surface's transmission at normal incidence (SlabCompose.h CoverageStatistics): coverage C and occupied transmittance
    // U = C T. Closure weights carry C only for a blended program; a masked surface that passed its alpha test has C = 1
    // (it is not dimmed by its alpha). MaterialsThroughput gives Q = (1 - C) + U, what forward transparency passes on.
    float coverage;  // C, BaseColorOpacity.a (deferred pixels are opaque: 1)
    float3 occupied; // U = C T (forward transparency; storage keeps none)
    float occlusion;
    float3 emission; // the folded root emission (N8): set by MaterialsFormFoldEmission, what storage writes
    bool overlay;    // composed at run time (header bit 14)
};

// Q = (1 - C) + U per channel: the share of light that passes the surface straight through (SlabCompose.h Throughput).
float3 MaterialsThroughput(float coverage, float3 occupied) { return saturate((1.0f - saturate(coverage)).xxx + occupied); }
float3 MaterialsFormThroughput(MaterialsForm f) { return MaterialsThroughput(f.coverage, f.occupied); }

MaterialsForm MaterialsFormEmpty()
{
    MaterialsForm f = (MaterialsForm)0;
    [unroll]
    for (uint n = 0; n < MATERIALS_FORM_MAX_NODES; ++n)
    {
        f.parent[n] = MATERIALS_FORM_NONE;
        f.child0[n] = MATERIALS_FORM_NONE;
        f.child1[n] = MATERIALS_FORM_NONE;
        f.kind[n] = MATERIALS_FORM_CLOSURE;
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_FORM_MAX_CLOSURES; ++i)
    {
        f.closures[i] = MaterialsDefaultClosure();
        [unroll]
        for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
        {
            f.extensionStrength[i][k] = 1.0f;
        }
    }
    f.root = MATERIALS_FORM_NONE;
    f.coverage = 1.0f;
    f.occlusion = 1.0f;
    return f;
}

bool MaterialsFormIsLeaf(MaterialsForm f, int n) { return n >= 0 && f.kind[n] == MATERIALS_FORM_CLOSURE; }
bool MaterialsFormIsMix(MaterialsForm f, int n) { return n >= 0 && f.kind[n] == (int)MATERIALS_SPLIT_MIX; }
bool MaterialsFormIsLayer(MaterialsForm f, int n) { return n >= 0 && f.kind[n] == (int)MATERIALS_SPLIT_LAYER; }
int MaterialsFormChild(MaterialsForm f, int n, uint side) { return side == 0u ? f.child0[n] : f.child1[n]; }

void MaterialsFormSetChild(inout MaterialsForm f, int n, uint side, int c)
{
    if (side == 0u)
    {
        f.child0[n] = c;
    }
    else
    {
        f.child1[n] = c;
    }
}

// P(n present | its parent present); 1 for the root (storage normalizes the root away).
float MaterialsFormFraction(MaterialsForm f, int n)
{
    const int p = f.parent[n];
    if (p < 0)
    {
        return 1.0f;
    }
    return f.weight[p] > 0.0f ? saturate(f.weight[n] / f.weight[p]) : 0.0f;
}

// Links node `child` under `split` on `side` (the CPU's FitTree::From for one path step).
void MaterialsFormLink(inout MaterialsForm f, int split, uint side, int child)
{
    MaterialsFormSetChild(f, split, side, child);
    f.parent[child] = split;
    f.side[child] = side;
}

// Whether node n lies in some Layer's top.
bool MaterialsFormInTop(MaterialsForm f, int n)
{
    bool inTop = false;
    [loop]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
    {
        const int p = f.parent[n];
        if (p < 0)
        {
            break;
        }
        inTop = inTop || (MaterialsFormIsLayer(f, p) && f.side[n] == 0u);
        n = p;
    }
    return inTop;
}

int MaterialsFormDepth(MaterialsForm f, int n)
{
    int d = 0;
    [loop]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
    {
        if (f.parent[n] < 0)
        {
            break;
        }
        n = f.parent[n];
        ++d;
    }
    return d;
}

// The highest node reached from n through Mix parents.
int MaterialsFormClusterTop(MaterialsForm f, int n)
{
    [loop]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
    {
        if (!MaterialsFormIsMix(f, f.parent[n]))
        {
            break;
        }
        n = f.parent[n];
    }
    return n;
}

// Adds `amount` to the weights of n's ancestors up to `top` (inclusive), clamped at 0.
void MaterialsFormAddToAncestors(inout MaterialsForm f, int n, int top, float amount)
{
    int a = f.parent[n];
    [loop]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
    {
        if (a < 0)
        {
            break;
        }
        f.weight[a] = max(f.weight[a] + amount, 0.0f);
        if (a == top)
        {
            break;
        }
        a = f.parent[a];
    }
}

// m takes n's place under n's parent.
void MaterialsFormReplace(inout MaterialsForm f, int n, int m)
{
    const int p = f.parent[n];
    f.parent[m] = p;
    f.side[m] = f.side[n];
    if (p < 0)
    {
        f.root = m;
    }
    else
    {
        MaterialsFormSetChild(f, p, f.side[n], m);
    }
}

// Removes leaf n; its sibling takes its parent split's place. The root leaf leaves an empty form.
void MaterialsFormSplice(inout MaterialsForm f, int n)
{
    const int p = f.parent[n];
    f.alive[n] = false;
    if (p < 0)
    {
        f.root = MATERIALS_FORM_NONE;
        return;
    }
    const int sibling = MaterialsFormChild(f, p, 1u - f.side[n]);
    MaterialsFormReplace(f, p, sibling);
    f.alive[p] = false;
}

// Bitmask over closures of the leaves beneath node n (closure ids < 32).
uint MaterialsFormLeafMask(MaterialsForm f, int n)
{
    uint mask = 0u;
    [loop]
    for (uint i = 0; i < f.closureCount; ++i)
    {
        if (!f.alive[i])
        {
            continue;
        }
        int a = (int)i;
        [loop]
        for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
        {
            if (a == n)
            {
                mask |= 1u << i;
                break;
            }
            a = f.parent[a];
            if (a < 0)
            {
                break;
            }
        }
    }
    return mask;
}

// The cluster at r (SlabFit.cpp Members): the leaves (a closure mask) and the first non-Mix splits (a node mask; node ids
// < 32) reached through Mix nodes.
void MaterialsFormMembers(MaterialsForm f, int r, out uint leaves, out uint layers)
{
    leaves = 0u;
    layers = 0u;
    int stack[MATERIALS_FORM_MAX_NODES];
    uint top = 0u;
    stack[top++] = r;
    [loop]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES && top > 0u; ++k)
    {
        const int n = stack[--top];
        if (MaterialsFormIsMix(f, n))
        {
            stack[top++] = f.child1[n];
            stack[top++] = f.child0[n];
        }
        else if (MaterialsFormIsLeaf(f, n))
        {
            leaves |= 1u << (uint)n;
        }
        else
        {
            layers |= 1u << (uint)n;
        }
    }
}

// Removes closures of zero weight (normal form N3: an absent closure is no closure), keeping the tree binary.
void MaterialsFormPrune(inout MaterialsForm f)
{
    [loop]
    for (uint i = 0; i < f.closureCount; ++i)
    {
        if (f.alive[i] && !(f.weight[i] > 0.0f))
        {
            MaterialsFormSplice(f, (int)i);
        }
    }
}

uint MaterialsFormAliveClosures(MaterialsForm f)
{
    uint count = 0u;
    [loop]
    for (uint i = 0; i < f.closureCount; ++i)
    {
        count += f.alive[i] ? 1u : 0u;
    }
    return count;
}

// --- The canonical tree (Materials_Renderer_Storage.md §8) -----------------------------------------------------------------
// Storage and lighting hold at most 4 closures, and their code must keep every array in registers: an array indexed by a
// value the compiler cannot fold lives in local memory, which made layout 7's encoder, decoder and lighting several times
// slower than layout 6. MaterialsTree is the form those paths use instead of MaterialsForm. It is pruned and canonical:
//   - closures 0..count-1 in preorder (the record's order);
//   - every node is the range [lo, hi] of the closures beneath it. In a canonical tree that range is contiguous, and a split's
//     children are [lo, m] and [m + 1, hi] for its split point m.
// So a node needs no id: its slot is a function of (lo, hi) (MaterialsTreeSlot), every loop over nodes runs over the
// compile-time ranges, and a node's children, parent and preorder rank follow from the ranges and a few bits. The only
// run-time choices left are a split's point m (2 bits) and whether a range is a node; a child's value is picked with a
// select over the few possible m. The kernel's fit and compose keep MaterialsForm (node ids a CPU plan names).
#ifndef MATERIALS_TREE_CLOSURES
#if MATERIALS_FORM_MAX_CLOSURES < 4
#define MATERIALS_TREE_CLOSURES MATERIALS_FORM_MAX_CLOSURES
#else
#define MATERIALS_TREE_CLOSURES 4
#endif
#endif
#if MATERIALS_FORM_MAX_NODES > 32
#error MaterialsTreeFromForm keeps node masks in 32 bits
#endif
// Slots: the closures, then one per range [lo, hi] with lo < hi (a possible split).
#define MATERIALS_TREE_SLOTS (MATERIALS_TREE_CLOSURES * (MATERIALS_TREE_CLOSURES + 1) / 2)

struct MaterialsTree
{
    uint count;     // closures, 0 (empty) to MATERIALS_TREE_CLOSURES
    uint splits;    // bit (slot - MATERIALS_TREE_CLOSURES): the range is a split
    uint layers;    // the same bit: that split is a Layer (else a Mix)
    uint splitAt;   // 2 bits per split: its point m, the last closure of its first child
    float weight[MATERIALS_TREE_SLOTS]; // area weights from the root (the root's need not be 1)
    MaterialsClosure closures[MATERIALS_TREE_CLOSURES];
    uint4 extensionWords[MATERIALS_TREE_CLOSURES][MATERIALS_EXTENSION_UNITS]; // MaterialsForm's
    float extensionStrength[MATERIALS_TREE_CLOSURES][MATERIALS_EXTENSION_SLOTS];
    float coverage;  // C (MaterialsForm)
    float3 occupied; // U = C T (MaterialsForm)
    float occlusion;
    float3 emission;
    bool overlay;
};

float3 MaterialsTreeThroughput(MaterialsTree t) { return MaterialsThroughput(t.coverage, t.occupied); }

// The slot of range [lo, hi] (lo <= hi < MATERIALS_TREE_CLOSURES): closure lo when lo == hi. A constant for constant arguments.
uint MaterialsTreeSlot(uint lo, uint hi)
{
    return lo == hi ? lo : MATERIALS_TREE_CLOSURES + lo * (2u * MATERIALS_TREE_CLOSURES - lo - 1u) / 2u + (hi - lo - 1u);
}
uint MaterialsTreeRangeMask(uint lo, uint hi) { return ((2u << hi) - 1u) & ~((1u << lo) - 1u); }

MaterialsTree MaterialsTreeEmpty()
{
    MaterialsTree t = (MaterialsTree)0;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        t.closures[i] = MaterialsDefaultClosure();
        [unroll]
        for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
        {
            t.extensionStrength[i][k] = 1.0f;
        }
    }
    t.coverage = 1.0f;
    t.occlusion = 1.0f;
    return t;
}

// A one-closure tree (an overlay source's one slab, OP7.6): the closure at weight 1, opaque.
MaterialsTree MaterialsTreeFromClosure(MaterialsClosure c)
{
    MaterialsTree t = MaterialsTreeEmpty();
    c.weight = 1.0f;
    t.count = 1u;
    t.closures[0] = c;
    t.weight[0] = 1.0f;
    return t;
}

bool MaterialsTreeExists(MaterialsTree t, uint lo, uint hi)
{
    return lo == hi ? lo < t.count : ((t.splits >> (MaterialsTreeSlot(lo, hi) - MATERIALS_TREE_CLOSURES)) & 1u) != 0u;
}
bool MaterialsTreeIsLayer(MaterialsTree t, uint lo, uint hi)
{
    return lo != hi && ((t.layers >> (MaterialsTreeSlot(lo, hi) - MATERIALS_TREE_CLOSURES)) & 1u) != 0u;
}
// Split [lo, hi]'s point m (lo <= m < hi).
uint MaterialsTreeSplitAt(MaterialsTree t, uint lo, uint hi)
{
    return (t.splitAt >> (2u * (MaterialsTreeSlot(lo, hi) - MATERIALS_TREE_CLOSURES))) & 3u;
}
// Marks [lo, hi] (lo < hi) a split at m.
void MaterialsTreeSetSplit(inout MaterialsTree t, uint lo, uint hi, uint m, bool layer)
{
    const uint bit = MaterialsTreeSlot(lo, hi) - MATERIALS_TREE_CLOSURES;
    t.splits |= 1u << bit;
    t.layers |= layer ? 1u << bit : 0u;
    t.splitAt = (t.splitAt & ~(3u << (2u * bit))) | (m << (2u * bit));
}

// The children's values of split [lo, hi] at its point m, for constant lo and hi: x0 = values[slot(lo, m)],
// x1 = values[slot(m + 1, hi)]. A select over the hi - lo possible points.
#define MATERIALS_TREE_CHILDREN(values, lo, hi, m, x0, x1)                                                                       \
    [unroll] for (uint childAt_ = (lo); childAt_ < (hi); ++childAt_)                                                            \
    {                                                                                                                            \
        if ((m) == childAt_)                                                                                                     \
        {                                                                                                                        \
            x0 = values[MaterialsTreeSlot((lo), childAt_)];                                                                      \
            x1 = values[MaterialsTreeSlot(childAt_ + 1u, (hi))];                                                                 \
        }                                                                                                                        \
    }

// The root's weight: closure 0's for one closure, else split [0, count - 1]'s.
float MaterialsTreeRootWeight(MaterialsTree t)
{
    float w = t.count > 0u ? t.weight[0] : 0.0f;
    [unroll]
    for (uint hi = 1; hi < MATERIALS_TREE_CLOSURES; ++hi)
    {
        w = t.count == hi + 1u ? t.weight[MaterialsTreeSlot(0u, hi)] : w;
    }
    return w;
}

// Node [lo, hi]'s parent: the smallest split that strictly contains it (constant lo and hi). found is false at the root.
struct MaterialsTreeParent
{
    bool found;
    bool first;     // the node is the parent's first child (child0)
    bool layer;
    uint mask;      // the parent's closures
    float weight;   // the parent's weight
};

MaterialsTreeParent MaterialsTreeParentOf(MaterialsTree t, uint lo, uint hi)
{
    MaterialsTreeParent p = (MaterialsTreeParent)0;
    [unroll]
    for (uint len = 1; len < MATERIALS_TREE_CLOSURES; ++len)
    {
        [unroll]
        for (uint a = 0; a + len < MATERIALS_TREE_CLOSURES; ++a)
        {
            const uint b = a + len;
            if (len > hi - lo && a <= lo && b >= hi && !p.found && MaterialsTreeExists(t, a, b))
            {
                p.found = true;
                p.first = a == lo;
                p.layer = MaterialsTreeIsLayer(t, a, b);
                p.mask = MaterialsTreeRangeMask(a, b);
                p.weight = t.weight[MaterialsTreeSlot(a, b)];
            }
        }
    }
    return p;
}

// P(node present | its parent present) (MaterialsFormFraction): 1 at the root.
float MaterialsTreeFraction(MaterialsTree t, uint lo, uint hi)
{
    const MaterialsTreeParent p = MaterialsTreeParentOf(t, lo, hi);
    if (!p.found)
    {
        return 1.0f;
    }
    return p.weight > 0.0f ? saturate(t.weight[MaterialsTreeSlot(lo, hi)] / p.weight) : 0.0f;
}

// Closure masks over the tree's Layers: closures in some Layer's top (inTop), and closures beneath a Layer whose top holds a
// closure of `interfaces` (the guide's sets, Materials_Storage_Layout.md §2.2: interfaces are the non-Fuzz closures).
void MaterialsTreeLayerMasks(MaterialsTree t, uint interfaces, out uint inTop, out uint beneath)
{
    inTop = 0u;
    beneath = 0u;
    [unroll]
    for (uint len = 1; len < MATERIALS_TREE_CLOSURES; ++len)
    {
        [unroll]
        for (uint a = 0; a + len < MATERIALS_TREE_CLOSURES; ++a)
        {
            const uint b = a + len;
            if (MaterialsTreeExists(t, a, b) && MaterialsTreeIsLayer(t, a, b))
            {
                const uint m = MaterialsTreeSplitAt(t, a, b);
                const uint top = MaterialsTreeRangeMask(a, m);
                inTop |= top;
                beneath |= (top & interfaces) != 0u ? MaterialsTreeRangeMask(m + 1u, b) : 0u;
            }
        }
    }
}

// The closures that are not Fuzz.
uint MaterialsTreeInterfaces(MaterialsTree t)
{
    uint mask = 0u;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        mask |= i < t.count && t.closures[i].kind != 1u ? 1u << i : 0u;
    }
    return mask;
}

// The heaviest top-interface closure (ties: the first in preorder), the one NormalRoughness holds (basis 0,
// Materials_Storage_Layout.md §2.2): non-Fuzz, beneath no Layer whose top holds a non-Fuzz closure. -1 if none.
int MaterialsTreeGuideClosure(MaterialsTree t)
{
    const uint interfaces = MaterialsTreeInterfaces(t);
    uint inTop;
    uint beneath;
    MaterialsTreeLayerMasks(t, interfaces, inTop, beneath);
    int best = -1;
    float bestWeight = -1.0f;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        const float w = t.weight[i];
        if ((interfaces & ~beneath & (1u << i)) != 0u && w > bestWeight)
        {
            bestWeight = w;
            best = (int)i;
        }
    }
    return best;
}

// Closure i's normal for a run-time i, as a select.
float3 MaterialsTreeNormal(MaterialsTree t, uint i)
{
    float3 n = t.closures[0].normal;
    [unroll]
    for (uint k = 1; k < MATERIALS_TREE_CLOSURES; ++k)
    {
        n = i == k ? t.closures[k].normal : n;
    }
    return n;
}

// A form's canonical tree: closures of zero weight pruned (N3), the rest in preorder, splits left with one child dropped (the
// child takes the split's place, as MaterialsFormSplice). Closures past MATERIALS_TREE_CLOSURES are dropped: the input is
// fitted. Node masks need MATERIALS_FORM_MAX_NODES <= 32. A writer that knows its shape builds the tree directly.
MaterialsTree MaterialsTreeFromForm(MaterialsForm f)
{
    MaterialsTree t = MaterialsTreeEmpty();
    t.coverage = f.coverage;
    t.occupied = f.occupied;
    t.occlusion = f.occlusion;
    t.emission = f.emission;
    t.overlay = f.overlay;
    if (f.root < 0)
    {
        return t;
    }
    // Per node: its ancestors (node mask) and the ancestors it lies in the second child of, by pointer doubling over constant
    // node indices (no dynamic indexing). Two closures' order is their sides at the one common ancestor where they differ.
    uint ancestors[MATERIALS_FORM_MAX_NODES];
    uint second[MATERIALS_FORM_MAX_NODES];
    [unroll]
    for (uint n = 0; n < MATERIALS_FORM_MAX_NODES; ++n)
    {
        const int p = f.parent[n];
        const bool linked = p >= 0 && p < (int)MATERIALS_FORM_MAX_NODES;
        ancestors[n] = linked ? 1u << (uint)p : 0u;
        second[n] = linked && f.side[n] == 1u ? 1u << (uint)p : 0u;
    }
    [unroll]
    for (uint reach = 1; reach < MATERIALS_FORM_MAX_NODES; reach *= 2u)
    {
        [unroll]
        for (uint n = 0; n < MATERIALS_FORM_MAX_NODES; ++n)
        {
            [unroll]
            for (uint q = 0; q < MATERIALS_FORM_MAX_NODES; ++q)
            {
                const bool up = q != n && ((ancestors[n] >> q) & 1u) != 0u;
                ancestors[n] |= up ? ancestors[q] : 0u;
                second[n] |= up ? second[q] : 0u;
            }
        }
    }
    uint survivors = 0u;
    [unroll]
    for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
    {
        survivors |= c < f.closureCount && f.alive[c] && f.weight[c] > 0.0f ? 1u << c : 0u;
    }
    uint rank[MATERIALS_FORM_MAX_CLOSURES];
    [unroll]
    for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
    {
        rank[c] = 0u;
        [unroll]
        for (uint d = 0; d < MATERIALS_FORM_MAX_CLOSURES; ++d)
        {
            const bool before = (second[c] & ~second[d] & ancestors[c] & ancestors[d]) != 0u;
            rank[c] += d != c && (survivors & (1u << d)) != 0u && before ? 1u : 0u;
        }
    }
    t.count = min(countbits(survivors), (uint)MATERIALS_TREE_CLOSURES);
    // Everything below is selects, no branches: the form's sizes are the kernel's (8 closures and more nodes), and a branch
    // per (node, closure) pair grows the shader past what WARP runs.
    [unroll]
    for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
    {
        [unroll]
        for (uint j = 0; j < MATERIALS_TREE_CLOSURES; ++j)
        {
            [flatten]
            if ((survivors & (1u << c)) != 0u && rank[c] == j)
            {
                t.closures[j] = f.closures[c];
                t.extensionWords[j] = f.extensionWords[c];
                t.extensionStrength[j] = f.extensionStrength[c];
                t.weight[j] = f.weight[c];
            }
        }
    }
    // The splits whose two children both keep a closure: per node, the ranks beneath it and those in its first child.
    [unroll]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
    {
        uint ranks = 0u;
        uint firstRanks = 0u;
        [unroll]
        for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
        {
            const bool under = (survivors & (1u << c)) != 0u && ((ancestors[c] >> k) & 1u) != 0u && rank[c] < MATERIALS_TREE_CLOSURES;
            const uint bit = under ? 1u << rank[c] : 0u;
            ranks |= bit;
            firstRanks |= ((second[c] >> k) & 1u) == 0u ? bit : 0u;
        }
        const bool split = f.alive[k] && !MaterialsFormIsLeaf(f, (int)k) && firstRanks != 0u && (ranks & ~firstRanks) != 0u;
        const uint lo = firstbitlow(ranks);
        const uint hi = firstbithigh(ranks);
        const uint m = firstbithigh(firstRanks);
        const uint slot = split ? MaterialsTreeSlot(lo, hi) : 0u;
        const uint bit = slot - MATERIALS_TREE_CLOSURES;
        t.splits |= split ? 1u << bit : 0u;
        t.layers |= split && MaterialsFormIsLayer(f, (int)k) ? 1u << bit : 0u;
        t.splitAt |= split ? m << (2u * bit) : 0u;
        [unroll]
        for (uint s = MATERIALS_TREE_CLOSURES; s < MATERIALS_TREE_SLOTS; ++s)
        {
            t.weight[s] = split && slot == s ? f.weight[k] : t.weight[s];
        }
    }
    return t;
}

// The tree as a MaterialsForm with the CPU's canonical node ids (closure i is node i, split s in preorder is node count + s).
MaterialsForm MaterialsFormFromTree(MaterialsTree t)
{
    MaterialsForm f = MaterialsFormEmpty();
    f.coverage = t.coverage;
    f.occupied = t.occupied;
    f.occlusion = t.occlusion;
    f.emission = t.emission;
    f.overlay = t.overlay;
    const uint n = t.count;
    if (n == 0u)
    {
        return f;
    }
    f.closureCount = n;
    f.nodeCount = 2u * n - 1u;
    // Each node's id: closures their own; a split count + its preorder rank among splits (the splits that contain it or end
    // before it starts).
    int ids[MATERIALS_TREE_SLOTS];
    [unroll]
    for (uint lo = 0; lo < MATERIALS_TREE_CLOSURES; ++lo)
    {
        [unroll]
        for (uint hi = lo; hi < MATERIALS_TREE_CLOSURES; ++hi)
        {
            uint before = 0u;
            [unroll]
            for (uint a = 0; a < MATERIALS_TREE_CLOSURES; ++a)
            {
                [unroll]
                for (uint b = a + 1u; b < MATERIALS_TREE_CLOSURES; ++b)
                {
                    const bool contains = a <= lo && b >= hi && (a != lo || b != hi);
                    before += MaterialsTreeExists(t, a, b) && (contains || b < lo) ? 1u : 0u;
                }
            }
            ids[MaterialsTreeSlot(lo, hi)] = lo == hi ? (int)lo : (int)(n + before);
        }
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if (i < n)
        {
            f.closures[i] = t.closures[i];
            f.extensionWords[i] = t.extensionWords[i];
            f.extensionStrength[i] = t.extensionStrength[i];
        }
    }
    f.root = n == 1u ? 0 : (int)n;
    // Node ids are run-time values below 2 MATERIALS_TREE_CLOSURES - 1: every write is a select over them, so the form's
    // arrays stay in registers.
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
            const int node = ids[MaterialsTreeSlot(lo, hi)];
            const float w = t.weight[MaterialsTreeSlot(lo, hi)];
            int a = MATERIALS_FORM_NONE;
            int b = MATERIALS_FORM_NONE;
            int kind = MATERIALS_FORM_CLOSURE;
            if (lo != hi)
            {
                const uint m = MaterialsTreeSplitAt(t, lo, hi);
                MATERIALS_TREE_CHILDREN(ids, lo, hi, m, a, b)
                kind = MaterialsTreeIsLayer(t, lo, hi) ? (int)MATERIALS_SPLIT_LAYER : (int)MATERIALS_SPLIT_MIX;
            }
            [unroll]
            for (uint k = 0; k < 2u * MATERIALS_TREE_CLOSURES - 1u; ++k)
            {
                if (node == (int)k)
                {
                    f.alive[k] = true;
                    f.weight[k] = w;
                    f.kind[k] = kind;
                    f.child0[k] = a;
                    f.child1[k] = b;
                }
                if (lo != hi && a == (int)k)
                {
                    f.parent[k] = node;
                    f.side[k] = 0u;
                }
                if (lo != hi && b == (int)k)
                {
                    f.parent[k] = node;
                    f.side[k] = 1u;
                }
            }
        }
    }
    return f;
}

#endif // MATERIALS_SURFACE_FORM_HLSLI
