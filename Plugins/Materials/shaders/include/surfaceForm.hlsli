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
    uint4 glintWords[MATERIALS_FORM_MAX_CLOSURES]; // the glint context as storage holds it (SlabEncodeGlint), with MATERIALS_CLOSURE_GLINT
    float glintStrength[MATERIALS_FORM_MAX_CLOSURES]; // Materials_Fit.md §2: S' = 1 + s (S - 1)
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
    float coverage;  // C, BaseColorOpacity.a (deferred pixels are opaque: 1)
    float occlusion;
    float3 emission; // the folded root emission (N8): set by MaterialsFormFoldEmission, what storage writes
    bool overlay;    // composed at run time (header bit 14)
};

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
        f.glintStrength[i] = 1.0f;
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

#endif // MATERIALS_SURFACE_FORM_HLSLI
