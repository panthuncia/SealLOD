#ifndef MATERIALS_SURFACE_LIGHTING_HLSLI
#define MATERIALS_SURFACE_LIGHTING_HLSLI

// Generic surface lighting (docs/material/Materials_Surface_Gpu.md §6; Materials_Normal_Form.md N4, N8): the twin of
// SlabCore's NormalFormModel with InterreflectionContext::ChainStates. For closure i with chain G_1..G_n (the Layers it lies
// beneath) and their tops,
//     A_i(L, V) = w_i sum over states s of the tops P(s) prod over present top leaves c of tau_c(L) tau_c(V) g_c(beneath c | s, i)
// A state is a set S of present top leaves: present internal nodes with no present leaf act as absent (their reflectance is
// 0 and their round trip 1), so S is a sufficient statistic. P(S) is a product over the tops of Q(top):
//     Q(n) = (1 - f_n) E(n) + f_n Qp(n);   Qp(leaf) = [leaf in S];   Qp(Layer) = Q(a) Q(b);
//     Qp(Mix) = f_a Qp(a) E(b) + f_b Qp(b) E(a) + (1 - f_a - f_b) E(a) E(b)
// with E(n) = [no leaf of n in S] and f the presence fractions. g_c is c's interface as a cover (SlabNormalForm.cpp LeafCover)
// interreflecting with the albedo beneath it, conditioned on S and on i present (SlabNormalForm.cpp Context::Beneath).
//
// The per-pixel part runs once (MaterialsLightingPrepare, over a canonical tree): every (closure, state) term with P and the
// view-side product P prod tau_c(V) g_c per lobe. Per light (MaterialsLightingEvaluate): each closure's BSDF through the kind
// dispatch (slabKinds.hlsli), each cover leaf's tau(L), and one product per term. 4 closures give at most 15 terms.
//
// Two versions of the sums: over MaterialsTree (storage and lighting; every array indexed by a constant, so in registers,
// Materials_Renderer_Storage.md §8) and over MaterialsForm by node id (MaterialsFormEmissionAt, for the kernel's forms of any
// size, which N8 folds before the fit).
//
// The includer defines the table loaders (slabTables.hlsli). Class specializations size the tree: simple pixels use
// MaterialsLightingSimple alone; small ones (2 closures, 1 cover) compile with MATERIALS_FORM_MAX_CLOSURES 2.

#include "MaterialsShaders/include/surfaceForm.hlsli"
#include "MaterialsShaders/include/surfaceKinds.hlsli"

// Lighting takes a canonical tree (MaterialsTree): MATERIALS_TREE_CLOSURES closures, at most 4.
#define MATERIALS_LIGHTING_MAX_CLOSURES MATERIALS_TREE_CLOSURES
#define MATERIALS_LIGHTING_MAX_TERMS ((1 << MATERIALS_LIGHTING_MAX_CLOSURES) - 1)

// --- The state sum's per-form data ----------------------------------------------------------------------------------------

struct MaterialsChainData
{
    int post[MATERIALS_FORM_MAX_NODES]; // alive nodes, children before parents
    uint postCount;
    uint leafMask[MATERIALS_FORM_MAX_NODES];
    float3 albedoDiffuse[MATERIALS_FORM_MAX_CLOSURES]; // each closure's average lobe albedos
    float3 albedoSpecular[MATERIALS_FORM_MAX_CLOSURES];
    float3 roundTrip[MATERIALS_FORM_MAX_CLOSURES];     // its interface's mean round trip
};

MaterialsChainData MaterialsChainPrepare(MaterialsForm f)
{
    MaterialsChainData d = (MaterialsChainData)0;
    // Post-order: a preorder with the children pushed first-side last, reversed.
    int pre[MATERIALS_FORM_MAX_NODES];
    uint count = 0u;
    if (f.root >= 0)
    {
        int stack[MATERIALS_FORM_MAX_NODES];
        uint top = 0u;
        stack[top++] = f.root;
        [loop]
        for (uint k = 0; k < MATERIALS_FORM_MAX_NODES && top > 0u; ++k)
        {
            const int n = stack[--top];
            pre[count++] = n;
            if (!MaterialsFormIsLeaf(f, n))
            {
                stack[top++] = f.child0[n];
                stack[top++] = f.child1[n];
            }
        }
    }
    d.postCount = count;
    [loop]
    for (uint k = 0; k < count; ++k)
    {
        const int n = pre[count - 1u - k];
        d.post[k] = n;
        d.leafMask[n] = MaterialsFormIsLeaf(f, n) ? 1u << (uint)n : d.leafMask[f.child0[n]] | d.leafMask[f.child1[n]];
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_FORM_MAX_CLOSURES; ++i)
    {
        if (i >= f.closureCount || !f.alive[i])
        {
            continue;
        }
        const SlabSurfaceResponse a = SlabClosureKindAverageAlbedo(MaterialsKindClosure(f.closures[i], 1.0f));
        d.albedoDiffuse[i] = a.diffuse;
        d.albedoSpecular[i] = a.specular;
        d.roundTrip[i] = SlabCoverKindMeanRoundTrip(MaterialsLeafCover(f.closures[i], 1.0f));
    }
    return d;
}

// The leaves in the tops of closure i's chain.
uint MaterialsChainTops(MaterialsForm f, MaterialsChainData d, int i)
{
    uint tops = 0u;
    int n = i;
    [loop]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
    {
        const int p = f.parent[n];
        if (p < 0)
        {
            break;
        }
        tops |= MaterialsFormIsLayer(f, p) && f.side[n] == 1u ? d.leafMask[f.child0[p]] : 0u;
        n = p;
    }
    return tops;
}

// P(S): the product over closure i's chain of Q(top).
float MaterialsChainProbability(MaterialsForm f, MaterialsChainData d, int i, uint present)
{
    float q[MATERIALS_FORM_MAX_NODES];
    float qp[MATERIALS_FORM_MAX_NODES];
    [loop]
    for (uint k = 0; k < d.postCount; ++k)
    {
        const int n = d.post[k];
        const float e = (d.leafMask[n] & present) == 0u ? 1.0f : 0.0f;
        float p;
        if (MaterialsFormIsLeaf(f, n))
        {
            p = 1.0f - e;
        }
        else
        {
            const int a = f.child0[n];
            const int b = f.child1[n];
            if (MaterialsFormIsLayer(f, n))
            {
                p = q[a] * q[b];
            }
            else
            {
                const float fa = MaterialsFormFraction(f, a);
                const float fb = MaterialsFormFraction(f, b);
                const float ea = (d.leafMask[a] & present) == 0u ? 1.0f : 0.0f;
                const float eb = (d.leafMask[b] & present) == 0u ? 1.0f : 0.0f;
                p = fa * qp[a] * eb + fb * qp[b] * ea + max(1.0f - fa - fb, 0.0f) * ea * eb;
            }
        }
        const float fn = MaterialsFormFraction(f, n);
        qp[n] = p;
        q[n] = (1.0f - fn) * e + fn * p;
    }
    float probability = 1.0f;
    int n = i;
    [loop]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
    {
        const int p = f.parent[n];
        if (p < 0)
        {
            break;
        }
        probability *= MaterialsFormIsLayer(f, p) && f.side[n] == 1u ? q[f.child0[p]] : 1.0f;
        n = p;
    }
    return probability;
}

// g of every present top leaf in state S for closure i: what lies beneath each, given the state and i present.
void MaterialsChainInterreflection(MaterialsForm f, MaterialsChainData d, int i, uint tops, uint present,
    out SlabCoverScale g[MATERIALS_FORM_MAX_CLOSURES])
{
    // Marks: 1 present, 0 absent, -1 by its fraction. i and its ancestors present, their Mix siblings absent; the tops' nodes
    // per S.
    int mark[MATERIALS_FORM_MAX_NODES];
    [unroll]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
    {
        mark[k] = -1;
    }
    int n = i;
    [loop]
    for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
    {
        mark[n] = 1;
        const int p = f.parent[n];
        if (p < 0)
        {
            break;
        }
        if (MaterialsFormIsMix(f, p))
        {
            const int other = MaterialsFormChild(f, p, 1u - f.side[n]);
            mark[other] = mark[other] == 1 ? 1 : 0;
        }
        n = p;
    }
    [loop]
    for (uint k = 0; k < d.postCount; ++k)
    {
        const int m = d.post[k];
        if ((d.leafMask[m] & tops) != 0u && (d.leafMask[m] & ~tops) == 0u)
        {
            mark[m] = (d.leafMask[m] & present) != 0u ? 1 : 0;
        }
    }
    // Reflected albedo and mean round trip of every node given it present, then the fraction-weighted forms (RF, RTF).
    float3 rfDiffuse[MATERIALS_FORM_MAX_NODES];
    float3 rfSpecular[MATERIALS_FORM_MAX_NODES];
    float3 rtf[MATERIALS_FORM_MAX_NODES];
    float3 rt[MATERIALS_FORM_MAX_NODES];
    [loop]
    for (uint k = 0; k < d.postCount; ++k)
    {
        const int m = d.post[k];
        float3 rd;
        float3 rs;
        if (MaterialsFormIsLeaf(f, m))
        {
            rd = d.albedoDiffuse[m];
            rs = d.albedoSpecular[m];
            rt[m] = d.roundTrip[m];
        }
        else
        {
            const int a = f.child0[m];
            const int b = f.child1[m];
            if (MaterialsFormIsMix(f, m))
            {
                rd = rfDiffuse[a] + rfDiffuse[b];
                rs = rfSpecular[a] + rfSpecular[b];
                const float fa = mark[a] == 1 ? 1.0f : (mark[a] == 0 ? 0.0f : MaterialsFormFraction(f, a));
                const float fb = mark[b] == 1 ? 1.0f : (mark[b] == 0 ? 0.0f : MaterialsFormFraction(f, b));
                rt[m] = rt[a] * fa + rt[b] * fb + (1.0f - fa - fb);
            }
            else
            {
                rd = rfDiffuse[a] + rfDiffuse[b] * rtf[a];
                rs = rfSpecular[a] + rfSpecular[b] * rtf[a];
                rt[m] = rtf[a] * rtf[b];
            }
        }
        const float fm = mark[m] == 1 ? 1.0f : (mark[m] == 0 ? 0.0f : MaterialsFormFraction(f, m));
        rfDiffuse[m] = fm > 0.0f ? rd * fm : 0.0f.xxx;
        rfSpecular[m] = fm > 0.0f ? rs * fm : 0.0f.xxx;
        rtf[m] = fm > 0.0f ? (1.0f - fm) + rt[m] * fm : 1.0f.xxx;
    }
    [unroll]
    for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
    {
        g[c] = SlabCoverScaleIdentity();
        if ((present & (1u << c)) == 0u)
        {
            continue;
        }
        // Beneath(c) = sum over the Layer tops on c's way up of mult * RF(bottom), mult the product of RTF(bottom) below.
        float3 belowDiffuse = 0.0f.xxx;
        float3 belowSpecular = 0.0f.xxx;
        float3 mult = 1.0f.xxx;
        int m = (int)c;
        [loop]
        for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
        {
            const int p = f.parent[m];
            if (p < 0)
            {
                break;
            }
            if (MaterialsFormIsLayer(f, p) && f.side[m] == 0u)
            {
                const int bottom = f.child1[p];
                belowDiffuse += mult * rfDiffuse[bottom];
                belowSpecular += mult * rfSpecular[bottom];
                mult *= rtf[bottom];
            }
            m = p;
        }
        g[c] = SlabCoverKindInterreflection(MaterialsLeafCover(f.closures[c], 1.0f), belowDiffuse, belowSpecular);
    }
}

// N8: the root emission at V, every closure's emission attenuated by its chain at V with g's emission scale.
float3 MaterialsFormEmissionAt(MaterialsForm f, float3 v)
{
    // Nothing emits (D193 (b)): no chain to walk.
    bool emits = false;
    [unroll]
    for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
    {
        emits = emits || (c < f.closureCount && f.alive[c] && f.weight[c] > 0.0f && any(f.closures[c].emission != 0.0f));
    }
    if (f.root < 0 || !emits)
    {
        return 0.0f.xxx;
    }
    const MaterialsChainData d = MaterialsChainPrepare(f);
    float3 tauV[MATERIALS_FORM_MAX_CLOSURES];
    [unroll]
    for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
    {
        tauV[c] = c < f.closureCount && f.alive[c] ? SlabCoverKindTransmission(MaterialsLeafCover(f.closures[c], 1.0f), dot(f.closures[c].normal, v))
                                                     : 0.0f.xxx;
    }
    float3 sum = 0.0f.xxx;
    [loop]
    for (uint i = 0; i < f.closureCount; ++i)
    {
        const float3 e = f.closures[i].emission;
        if (!f.alive[i] || !(f.weight[i] > 0.0f) || all(e == 0.0f))
        {
            continue;
        }
        const uint tops = MaterialsChainTops(f, d, (int)i);
        float3 attenuation = 0.0f.xxx;
        uint present = tops;
        [loop]
        for (uint k = 0; k < (1u << MATERIALS_FORM_MAX_CLOSURES); ++k)
        {
            const float probability = MaterialsChainProbability(f, d, (int)i, present);
            if (probability > 0.0f)
            {
                SlabCoverScale g[MATERIALS_FORM_MAX_CLOSURES];
                MaterialsChainInterreflection(f, d, (int)i, tops, present, g);
                float3 product = probability.xxx;
                [unroll]
                for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
                {
                    product *= (present & (1u << c)) != 0u ? tauV[c] * g[c].emission : 1.0f.xxx;
                }
                attenuation += product;
            }
            if (present == 0u)
            {
                break;
            }
            present = (present - 1u) & tops;
        }
        sum += f.weight[i] * attenuation * e;
    }
    return sum;
}

// N8's fold (Materials_Surface_Gpu.md §6): the root emission at V into f.emission, the closures' emission cleared. The kernel
// runs it after composition and before the fit, so the fit's merges cannot move emission through covers.
void MaterialsFormFoldEmission(inout MaterialsForm f, float3 v)
{
    f.emission += MaterialsFormEmissionAt(f, v);
    [unroll]
    for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
    {
        f.closures[c].emission = 0.0f.xxx;
    }
}

// --- The state sum over a canonical tree --------------------------------------------------------------------------------
// The same sums over MaterialsTree (surfaceForm.hlsli): nodes are ranges, visited children first by length, so every array is
// indexed by a constant and stays in registers. Storage and lighting use these; the node-id versions above serve the kernel's
// forms (MaterialsFormEmissionAt), whose size and ids a plan sets.

struct MaterialsTreeChain
{
    float fraction[MATERIALS_TREE_SLOTS]; // P(node present | parent present): 1 at the root
    uint mixSiblings[MATERIALS_TREE_SLOTS]; // the parent's closures when the parent is a Mix, else 0
    float3 albedoDiffuse[MATERIALS_TREE_CLOSURES]; // each closure's average lobe albedos
    float3 albedoSpecular[MATERIALS_TREE_CLOSURES];
    float3 roundTrip[MATERIALS_TREE_CLOSURES];     // its interface's mean round trip
};

MaterialsTreeChain MaterialsTreeChainPrepare(MaterialsTree t)
{
    MaterialsTreeChain d = (MaterialsTreeChain)0;
    [unroll]
    for (uint lo = 0; lo < MATERIALS_TREE_CLOSURES; ++lo)
    {
        [unroll]
        for (uint hi = lo; hi < MATERIALS_TREE_CLOSURES; ++hi)
        {
            const uint slot = MaterialsTreeSlot(lo, hi);
            const MaterialsTreeParent p = MaterialsTreeParentOf(t, lo, hi);
            d.fraction[slot] = !p.found ? 1.0f : (p.weight > 0.0f ? saturate(t.weight[slot] / p.weight) : 0.0f);
            d.mixSiblings[slot] = p.found && !p.layer ? p.mask : 0u;
        }
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if (i >= t.count)
        {
            continue;
        }
        const SlabSurfaceResponse a = SlabClosureKindAverageAlbedo(MaterialsKindClosure(t.closures[i], 1.0f));
        d.albedoDiffuse[i] = a.diffuse;
        d.albedoSpecular[i] = a.specular;
        d.roundTrip[i] = SlabCoverKindMeanRoundTrip(MaterialsLeafCover(t.closures[i], 1.0f));
    }
    return d;
}

// The closures in the tops of closure i's chain: the first children of the Layers i lies in the second child of. They precede
// i in preorder, so a state of i's tops is a subset of closures 0..i-1.
uint MaterialsTreeTops(MaterialsTree t, uint i)
{
    uint tops = 0u;
    [unroll]
    for (uint a = 0; a < MATERIALS_TREE_CLOSURES; ++a)
    {
        [unroll]
        for (uint b = a + 1u; b < MATERIALS_TREE_CLOSURES; ++b)
        {
            const uint m = MaterialsTreeSplitAt(t, a, b);
            tops |= MaterialsTreeExists(t, a, b) && MaterialsTreeIsLayer(t, a, b) && a <= i && i <= b && i > m ? MaterialsTreeRangeMask(a, m) : 0u;
        }
    }
    return tops;
}

// P(S): the product over closure i's chain of Q(top) (MaterialsChainProbability).
float MaterialsTreeProbability(MaterialsTree t, MaterialsTreeChain d, uint i, uint present)
{
    float q[MATERIALS_TREE_SLOTS];
    float qp[MATERIALS_TREE_SLOTS];
    [unroll]
    for (uint len = 0; len < MATERIALS_TREE_CLOSURES; ++len)
    {
        [unroll]
        for (uint lo = 0; lo + len < MATERIALS_TREE_CLOSURES; ++lo)
        {
            const uint hi = lo + len;
            const uint slot = MaterialsTreeSlot(lo, hi);
            const float e = (MaterialsTreeRangeMask(lo, hi) & present) == 0u ? 1.0f : 0.0f;
            float p = 1.0f - e;
            if (len > 0u)
            {
                const uint m = MaterialsTreeSplitAt(t, lo, hi);
                float qa = 0.0f, qb = 0.0f, qpa = 0.0f, qpb = 0.0f, fa = 0.0f, fb = 0.0f;
                MATERIALS_TREE_CHILDREN(q, lo, hi, m, qa, qb)
                MATERIALS_TREE_CHILDREN(qp, lo, hi, m, qpa, qpb)
                MATERIALS_TREE_CHILDREN(d.fraction, lo, hi, m, fa, fb)
                const float ea = (MaterialsTreeRangeMask(lo, m) & present) == 0u ? 1.0f : 0.0f;
                const float eb = (MaterialsTreeRangeMask(m + 1u, hi) & present) == 0u ? 1.0f : 0.0f;
                p = MaterialsTreeIsLayer(t, lo, hi) ? qa * qb : fa * qpa * eb + fb * qpb * ea + max(1.0f - fa - fb, 0.0f) * ea * eb;
            }
            const float fn = d.fraction[slot];
            qp[slot] = p;
            q[slot] = (1.0f - fn) * e + fn * p;
        }
    }
    float probability = 1.0f;
    [unroll]
    for (uint a = 0; a < MATERIALS_TREE_CLOSURES; ++a)
    {
        [unroll]
        for (uint b = a + 1u; b < MATERIALS_TREE_CLOSURES; ++b)
        {
            const uint m = MaterialsTreeSplitAt(t, a, b);
            float top = 1.0f;
            float unused = 1.0f;
            MATERIALS_TREE_CHILDREN(q, a, b, m, top, unused)
            probability *= MaterialsTreeExists(t, a, b) && MaterialsTreeIsLayer(t, a, b) && a <= i && i <= b && i > m ? top : 1.0f;
        }
    }
    return probability;
}

// g of every present top leaf in state S for closure i (MaterialsChainInterreflection): what lies beneath each, given the
// state and i present.
void MaterialsTreeInterreflection(MaterialsTree t, MaterialsTreeChain d, uint i, uint tops, uint present,
    out SlabCoverScale g[MATERIALS_TREE_CLOSURES])
{
    // Each node's presence: 1 on i's path, 0 for a Mix sibling of it, by S inside the tops, else its fraction.
    float marked[MATERIALS_TREE_SLOTS];
    [unroll]
    for (uint lo = 0; lo < MATERIALS_TREE_CLOSURES; ++lo)
    {
        [unroll]
        for (uint hi = lo; hi < MATERIALS_TREE_CLOSURES; ++hi)
        {
            const uint slot = MaterialsTreeSlot(lo, hi);
            const uint mask = MaterialsTreeRangeMask(lo, hi);
            const bool onPath = lo <= i && i <= hi;
            float f = onPath ? 1.0f : (((d.mixSiblings[slot] >> i) & 1u) != 0u ? 0.0f : d.fraction[slot]);
            f = (mask & ~tops) == 0u ? ((mask & present) != 0u ? 1.0f : 0.0f) : f;
            marked[slot] = f;
        }
    }
    // Reflected albedo and mean round trip of every node given it present, then the presence-weighted forms (RF, RTF).
    float3 rfDiffuse[MATERIALS_TREE_SLOTS];
    float3 rfSpecular[MATERIALS_TREE_SLOTS];
    float3 rtf[MATERIALS_TREE_SLOTS];
    float3 rt[MATERIALS_TREE_SLOTS];
    [unroll]
    for (uint len = 0; len < MATERIALS_TREE_CLOSURES; ++len)
    {
        [unroll]
        for (uint lo = 0; lo + len < MATERIALS_TREE_CLOSURES; ++lo)
        {
            const uint hi = lo + len;
            const uint slot = MaterialsTreeSlot(lo, hi);
            float3 rd;
            float3 rs;
            if (len == 0u)
            {
                rd = d.albedoDiffuse[lo];
                rs = d.albedoSpecular[lo];
                rt[slot] = d.roundTrip[lo];
            }
            else
            {
                const uint m = MaterialsTreeSplitAt(t, lo, hi);
                float3 rda = 0.0f.xxx, rdb = 0.0f.xxx, rsa = 0.0f.xxx, rsb = 0.0f.xxx, rtfa = 1.0f.xxx, rtfb = 1.0f.xxx, rta = 1.0f.xxx, rtb = 1.0f.xxx;
                float fa = 0.0f, fb = 0.0f;
                MATERIALS_TREE_CHILDREN(rfDiffuse, lo, hi, m, rda, rdb)
                MATERIALS_TREE_CHILDREN(rfSpecular, lo, hi, m, rsa, rsb)
                MATERIALS_TREE_CHILDREN(rtf, lo, hi, m, rtfa, rtfb)
                MATERIALS_TREE_CHILDREN(rt, lo, hi, m, rta, rtb)
                MATERIALS_TREE_CHILDREN(marked, lo, hi, m, fa, fb)
                if (MaterialsTreeIsLayer(t, lo, hi))
                {
                    rd = rda + rdb * rtfa;
                    rs = rsa + rsb * rtfa;
                    rt[slot] = rtfa * rtfb;
                }
                else
                {
                    rd = rda + rdb;
                    rs = rsa + rsb;
                    rt[slot] = rta * fa + rtb * fb + (1.0f - fa - fb);
                }
            }
            const float fm = marked[slot];
            rfDiffuse[slot] = fm > 0.0f ? rd * fm : 0.0f.xxx;
            rfSpecular[slot] = fm > 0.0f ? rs * fm : 0.0f.xxx;
            rtf[slot] = fm > 0.0f ? (1.0f - fm) + rt[slot] * fm : 1.0f.xxx;
        }
    }
    [unroll]
    for (uint c = 0; c < MATERIALS_TREE_CLOSURES; ++c)
    {
        g[c] = SlabCoverScaleIdentity();
        if ((present & (1u << c)) == 0u)
        {
            continue;
        }
        // Beneath(c) = sum over the Layers c lies in the top of, inner first, of mult * RF(bottom), mult the product of
        // RTF(bottom) below.
        float3 belowDiffuse = 0.0f.xxx;
        float3 belowSpecular = 0.0f.xxx;
        float3 mult = 1.0f.xxx;
        [unroll]
        for (uint len = 1; len < MATERIALS_TREE_CLOSURES; ++len)
        {
            [unroll]
            for (uint a = 0; a + len < MATERIALS_TREE_CLOSURES; ++a)
            {
                const uint b = a + len;
                if (a > c || c > b || !MaterialsTreeExists(t, a, b) || !MaterialsTreeIsLayer(t, a, b))
                {
                    continue;
                }
                const uint m = MaterialsTreeSplitAt(t, a, b);
                float3 unused = 0.0f.xxx, bottomDiffuse = 0.0f.xxx, bottomSpecular = 0.0f.xxx, bottomRtf = 1.0f.xxx;
                MATERIALS_TREE_CHILDREN(rfDiffuse, a, b, m, unused, bottomDiffuse)
                MATERIALS_TREE_CHILDREN(rfSpecular, a, b, m, unused, bottomSpecular)
                MATERIALS_TREE_CHILDREN(rtf, a, b, m, unused, bottomRtf)
                if (c <= m)
                {
                    belowDiffuse += mult * bottomDiffuse;
                    belowSpecular += mult * bottomSpecular;
                    mult *= bottomRtf;
                }
            }
        }
        g[c] = SlabCoverKindInterreflection(MaterialsLeafCover(t.closures[c], 1.0f), belowDiffuse, belowSpecular);
    }
}

// N8 for a canonical tree (MaterialsFormEmissionAt).
float3 MaterialsTreeEmissionAt(MaterialsTree t, float3 v)
{
    if (t.count == 0u)
    {
        return 0.0f.xxx;
    }
    const MaterialsTreeChain d = MaterialsTreeChainPrepare(t);
    float3 tauV[MATERIALS_TREE_CLOSURES];
    [unroll]
    for (uint c = 0; c < MATERIALS_TREE_CLOSURES; ++c)
    {
        tauV[c] = c < t.count ? SlabCoverKindTransmission(MaterialsLeafCover(t.closures[c], 1.0f), dot(t.closures[c].normal, v)) : 0.0f.xxx;
    }
    // One loop over (closure i, state S) pairs, as MaterialsLightingPrepare's term slots: j + 1 = 2^i + S.
    float3 sum = 0.0f.xxx;
    [loop]
    for (uint j = 0; j < (1u << MATERIALS_TREE_CLOSURES) - 1u; ++j)
    {
        const uint i = firstbithigh(j + 1u);
        const uint state = j + 1u - (1u << i);
        if (i >= t.count)
        {
            break;
        }
        float3 e = t.closures[0].emission;
        float w = t.weight[0];
        [unroll]
        for (uint k = 1; k < MATERIALS_TREE_CLOSURES; ++k)
        {
            e = i == k ? t.closures[k].emission : e;
            w = i == k ? t.weight[k] : w;
        }
        const uint tops = MaterialsTreeTops(t, i);
        if (!(w > 0.0f) || all(e == 0.0f) || (state & ~tops) != 0u)
        {
            continue;
        }
        const float probability = MaterialsTreeProbability(t, d, i, state);
        if (!(probability > 0.0f))
        {
            continue;
        }
        SlabCoverScale g[MATERIALS_TREE_CLOSURES];
        MaterialsTreeInterreflection(t, d, i, tops, state, g);
        float3 product = probability.xxx;
        [unroll]
        for (uint c = 0; c < MATERIALS_TREE_CLOSURES; ++c)
        {
            product *= (state & (1u << c)) != 0u ? tauV[c] * g[c].emission : 1.0f.xxx;
        }
        sum += w * product * e;
    }
    return sum;
}

// N8's fold for a canonical tree (MaterialsFormFoldEmission).
void MaterialsTreeFoldEmission(inout MaterialsTree t, float3 v)
{
    t.emission += MaterialsTreeEmissionAt(t, v);
    [unroll]
    for (uint c = 0; c < MATERIALS_TREE_CLOSURES; ++c)
    {
        t.closures[c].emission = 0.0f.xxx;
    }
}

// --- Lighting --------------------------------------------------------------------------------------------------------------

// Term slot j holds closure i = firstbithigh(j + 1) in state S = j + 1 - 2^i, a subset of closures 0..i-1 (MaterialsTreeTops):
// closure i owns slots 2^i - 1 .. 2^(i+1) - 2. A slot whose state is not one of i's (or has P(S) = 0) holds 0. Every slot's
// closure and state are constants, so a light's sum indexes nothing at run time.
struct MaterialsLightingSurface
{
    SlabSurfaceClosure closures[MATERIALS_LIGHTING_MAX_CLOSURES]; // weight 0: absent
    SlabSurfaceCover covers[MATERIALS_LIGHTING_MAX_CLOSURES];     // each closure's interface as a cover
    // The extensions: bit c * MATERIALS_EXTENSION_SLOTS + k for closure c's k-th, its words as storage holds them
    // (its payload is decoded per light, PayloadOf) and its strength.
    uint extensions;
    uint4 extensionWords[MATERIALS_LIGHTING_MAX_CLOSURES][MATERIALS_EXTENSION_UNITS];
    float extensionStrength[MATERIALS_LIGHTING_MAX_CLOSURES][MATERIALS_EXTENSION_SLOTS];
#if MATERIALS_REGISTERED_EXTENSIONS
    uint extensionList[MATERIALS_LIGHTING_MAX_CLOSURES]; // each closure's MaterialsClosureExtensionList: the slots' kinds
#endif
    uint coverMask; // closures some term's state holds: their tau(L) is needed per light
    uint transmitting; // OP10.5: closures with a transmission lobe (a Slab closure's folded diffuse transmission, p2.w)
    float3 termDiffuse[MATERIALS_LIGHTING_MAX_TERMS];  // P(S) prod tau_c(V) g_c, diffuse
    float3 termSpecular[MATERIALS_LIGHTING_MAX_TERMS]; // the same with the specular g
};

#if SLAB_SURFACE_TRANSMISSION && SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
// Closure c's Interior extensions' diffuse transmission at their strengths (OP10.5): albedo rgb, weight w (SlabSurfaceInterior's).
// OP10.9: their specular transmission likewise in `specular`, its dispersion, and whether one of them is a volume (thick), with the
// volume's absorption sigma_a (1/m; D160's raster Beer-Lambert).
float4 MaterialsTreeTransmissionTerms(MaterialsTree t, uint c, out float4 specular, out float dispersion, out bool volume, out float3 sigmaA)
{
    float4 sum = 0.0f.xxxx;
    specular = 0.0f.xxxx;
    dispersion = 0.0f;
    volume = false;
    sigmaA = 0.0f.xxx;
    const uint list = MaterialsClosureExtensionList(t.closures[c]);
    [unroll]
    for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
    {
        const uint kind = MaterialsExtensionListKind(list, k);
        [branch]
        if (k < MaterialsExtensionListCount(list) && MaterialsExtensionIsInterior(kind))
        {
            const uint4 words0 = t.extensionWords[c][k * MATERIALS_EXTENSION_SLOT_UNITS];
#if MATERIALS_EXTENSION_SLOT_UNITS > 1
            const uint4 words1 = t.extensionWords[c][k * MATERIALS_EXTENSION_SLOT_UNITS + 1u];
#else
            const uint4 words1 = uint4(0u, 0u, 0u, 0u);
#endif
            SlabSurfaceExtension e = SlabExtensionKindPayloadOf(kind, words0, words1);
            e.kind = kind;
            e.closure = c;
            e.strength = t.extensionStrength[c][k];
            const SlabSurfaceInterior m = SlabExtensionKindInterior(e);
            sum += m.diffuseTransmission * saturate(e.strength);
            specular += m.specularTransmission * saturate(e.strength);
            dispersion = max(dispersion, m.dispersion);
            volume = volume || m.hasVolume;
            if (m.hasVolume)
            {
                sigmaA = max(sigmaA, m.sigmaA);
            }
        }
    }
    return sum;
}

float4 MaterialsTreeDiffuseTransmission(MaterialsTree t, uint c, out float4 specular, out float dispersion, out bool volume)
{
    float3 sigmaA;
    return MaterialsTreeTransmissionTerms(t, c, specular, dispersion, volume, sigmaA);
}

// OP10.9 (D160): closure f's specular transmission as raster's forward (blended) bucket passes it toward v: `through` the closure's
// area weight times its albedo times 1 - its specular albedo, per channel (0 without one); thick with an INTERIOR volume beneath (it
// refracts, clodHostShade.hlsli), else thin (straight through, in the tree's Q); the interface's IOR (from the mean F0, as the path
// tracer takes it, W229), clamped roughness and normal, the dispersion and the volume's absorption.
struct MaterialsSpecularThrough
{
    float3 through;
    bool thick;
    float ior;
    float roughness;
    float dispersion;
    float3 sigmaA;
    float3 normal;
};

MaterialsSpecularThrough MaterialsTreeClosureSpecularThrough(MaterialsTree t, uint f, float3 v)
{
    MaterialsSpecularThrough r = (MaterialsSpecularThrough)0;
    [branch]
    if (f < t.count && t.closures[f].kind == SLAB_CLOSURE_KIND_SLAB && MaterialsClosureExtensionList(t.closures[f]) != 0u)
    {
        float4 specular;
        float dispersion;
        bool volume;
        float3 sigmaA;
        MaterialsTreeTransmissionTerms(t, f, specular, dispersion, volume, sigmaA);
        [branch]
        if (any(specular.rgb > 0.0f))
        {
            const SlabSurfaceClosure c = MaterialsKindClosure(t.closures[f], 1.0f);
            r.through = t.weight[f] * SlabClosureSlabStraightThrough(c, saturate(specular.rgb), abs(dot(c.normal, v)));
            r.thick = volume;
            const float3 f0 = saturate(c.p1.rgb);
            r.ior = SlabDielectricIorFromF0((f0.r + f0.g + f0.b) * (1.0f / 3.0f));
            r.roughness = SlabClampRoughness(SlabClosureSlabRoughness(c));
            r.dispersion = dispersion;
            r.sigmaA = sigmaA;
            r.normal = c.normal;
        }
    }
    return r;
}

// What the tree's thin specular transmissions pass straight through toward v (their `through`, summed): raster adds it to the tree's
// Q (clodHostShade.hlsli). Thick ones refract instead (ClodHostRefractedBackground).
float3 MaterialsTreeSpecularThrough(MaterialsTree t, float3 v)
{
    float3 through = 0.0f.xxx;
    [unroll]
    for (uint f = 0; f < MATERIALS_LIGHTING_MAX_CLOSURES; ++f)
    {
        const MaterialsSpecularThrough s = MaterialsTreeClosureSpecularThrough(t, f, v);
        if (!s.thick)
        {
            through += s.through;
        }
    }
    return through;
}
#endif

// The per-pixel part, for a canonical tree (MaterialsDecodeTree).
MaterialsLightingSurface MaterialsLightingPrepare(MaterialsTree t, float3 v)
{
    MaterialsLightingSurface s = (MaterialsLightingSurface)0;
#if SLAB_SURFACE_TRANSMISSION && SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
    // Diffuse transmission (OP10.5): each Slab closure's Interior extensions fold in before anything reads its albedos (SlabCore
    // SlabSurfaceModel's FoldInteriors): the diffuse albedo times 1 - t here, so the covers' interreflection sees the reflected
    // share alone, and the transmission albedo in the kind closure's p2.w below.
    float transmissionPacked[MATERIALS_LIGHTING_MAX_CLOSURES];
    [unroll]
    for (uint f = 0; f < MATERIALS_LIGHTING_MAX_CLOSURES; ++f)
    {
        transmissionPacked[f] = 0.0f;
        [branch]
        if (f < t.count && t.closures[f].kind == SLAB_CLOSURE_KIND_SLAB && MaterialsClosureExtensionList(t.closures[f]) != 0u)
        {
            float4 specular;
            float dispersion;
            bool volume;
            const float4 transmission = MaterialsTreeDiffuseTransmission(t, f, specular, dispersion, volume);
            if (specular.w > 0.0f || any(specular.rgb > 0.0f))
            {
                // OP10.9: specular transmission, thick with a volume; it takes the place of diffuse transmission (W228).
                t.closures[f].diffuseAlbedo *= 1.0f - saturate(specular.w);
                transmissionPacked[f] = SlabPackSpecularTransmission(specular.rgb, !volume, dispersion);
            }
            else if (transmission.w > 0.0f || any(transmission.rgb > 0.0f))
            {
                t.closures[f].diffuseAlbedo *= 1.0f - saturate(transmission.w);
                transmissionPacked[f] = SlabPackTransmission(transmission.rgb);
            }
        }
    }
#endif
    const MaterialsTreeChain d = MaterialsTreeChainPrepare(t);
    float3 tauV[MATERIALS_LIGHTING_MAX_CLOSURES];
    [unroll]
    for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        const bool alive = c < t.count;
        const float w = alive ? t.weight[c] : 0.0f;
        s.closures[c] = MaterialsKindClosure(t.closures[c], w);
#if SLAB_SURFACE_TRANSMISSION && SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
        s.closures[c].p2.w = transmissionPacked[c];
#endif
#if SLAB_SURFACE_TRANSMISSION
        s.transmitting |= w > 0.0f && SlabClosureKindLobeEligible(s.closures[c], SLAB_LOBE_TRANSMISSION) ? 1u << c : 0u;
#endif
        s.covers[c] = MaterialsLeafCover(t.closures[c], w);
        s.extensionWords[c] = t.extensionWords[c];
        s.extensionStrength[c] = t.extensionStrength[c];
        const uint list = alive ? MaterialsClosureExtensionList(t.closures[c]) : 0u;
#if MATERIALS_REGISTERED_EXTENSIONS
        s.extensionList[c] = list;
#endif
        [unroll]
        for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
        {
            bool lit = k < MaterialsExtensionListCount(list);
#if SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
            // An Interior extension describes the medium beneath the closure; it shapes no reflection (OP10.4).
            lit = lit && !MaterialsExtensionIsInterior(MaterialsExtensionListKind(list, k));
#endif
            s.extensions |= lit ? 1u << (c * MATERIALS_EXTENSION_SLOTS + k) : 0u;
        }
        tauV[c] = SlabCoverKindTransmission(s.covers[c], dot(s.covers[c].normal, v));
    }
    [loop]
    for (uint j = 0; j < MATERIALS_LIGHTING_MAX_TERMS; ++j)
    {
        const uint i = firstbithigh(j + 1u);
        const uint state = j + 1u - (1u << i);
        if (i >= t.count)
        {
            break;
        }
        float w = t.weight[0];
        [unroll]
        for (uint k = 1; k < MATERIALS_LIGHTING_MAX_CLOSURES; ++k)
        {
            w = i == k ? t.weight[k] : w;
        }
        const uint tops = MaterialsTreeTops(t, i);
        if (!(w > 0.0f) || (state & ~tops) != 0u)
        {
            continue;
        }
        const float probability = MaterialsTreeProbability(t, d, i, state);
        if (!(probability > 0.0f))
        {
            continue;
        }
        SlabCoverScale g[MATERIALS_TREE_CLOSURES];
        MaterialsTreeInterreflection(t, d, i, tops, state, g);
        float3 dv = probability.xxx;
        float3 sv = probability.xxx;
        [unroll]
        for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
        {
            if ((state & (1u << c)) != 0u)
            {
                dv *= tauV[c] * g[c].diffuse;
                sv *= tauV[c] * g[c].specular;
            }
        }
        [unroll]
        for (uint slot = 0; slot < MATERIALS_LIGHTING_MAX_TERMS; ++slot)
        {
            s.termDiffuse[slot] = slot == j ? dv : s.termDiffuse[slot];
            s.termSpecular[slot] = slot == j ? sv : s.termSpecular[slot];
        }
        s.coverMask |= state;
    }
    return s;
}

// Closure i for a run-time i, as a select.
SlabSurfaceClosure MaterialsLightingClosureAt(MaterialsLightingSurface s, uint i)
{
    SlabSurfaceClosure c = s.closures[0];
    [unroll]
    for (uint k = 1; k < MATERIALS_LIGHTING_MAX_CLOSURES; ++k)
    {
        if (i == k)
        {
            c = s.closures[k];
        }
    }
    return c;
}

// One closure's BSDF times the cosine, in its own frame, without its extensions (MaterialsLightingExtension applies them).
SlabSurfaceResponse MaterialsLightingClosure(SlabSurfaceClosure closure, float3 l, float3 v)
{
    SlabSurfaceResponse r = (SlabSurfaceResponse)0;
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 ll = SlabToLocal(frame, l);
    const float3 vl = SlabToLocal(frame, v);
    if (closure.weight <= 0.0f || ll.z <= 0.0f || vl.z <= 0.0f)
    {
        return r;
    }
    r = SlabClosureKindEvaluateLocal(closure, ll, vl);
    r.diffuse *= ll.z;
    r.specular *= ll.z;
    r.transmission = 0.0f.xxx;
    return r;
}

#if SLAB_SURFACE_TRANSMISSION
// One closure's transmission lobe times |cos| for l below its horizon (OP10.4); 0 otherwise.
float3 MaterialsLightingClosureTransmission(SlabSurfaceClosure closure, float3 l, float3 v)
{
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 ll = SlabToLocal(frame, l);
    const float3 vl = SlabToLocal(frame, v);
    if (!(closure.weight > 0.0f) || ll.z >= 0.0f || vl.z <= 0.0f)
    {
        return 0.0f.xxx;
    }
    return SlabClosureKindEvaluateLocal(closure, ll, vl).transmission * -ll.z;
}
#endif

// Registered Fresnel, Frame or Interior extension kinds exist (OP9.5b, OP10.4): lighting dispatches on each extension's interface, the factor on a
// closure's specular is per channel and a Frame extension turns its closure's frame. Without them the code below is the
// Distribution path alone, as before.
#if SLAB_REGISTERED_FRESNEL_EXTENSION_COUNT > 0 || SLAB_REGISTERED_FRAME_EXTENSION_COUNT > 0 || SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
#define MATERIALS_LIGHTING_TYPED_EXTENSIONS 1
#define MATERIALS_LIGHTING_FACTOR float3
#else
#define MATERIALS_LIGHTING_TYPED_EXTENSIONS 0
#define MATERIALS_LIGHTING_FACTOR float
#endif

// Closure i's extension in slot k: its stored words, strength and kind, selected (constant or run-time i and k). Without
// registered extension kinds the kind is the glint's, so every dispatch on it folds.
void MaterialsLightingExtensionSlot(MaterialsLightingSurface s, uint i, uint slot, out uint4 words0, out uint4 words1, out float strength, out uint kind)
{
    words0 = uint4(0u, 0u, 0u, 0u);
    words1 = uint4(0u, 0u, 0u, 0u);
    strength = 0.0f;
    kind = SLAB_EXTENSION_KIND_GLINT;
    [unroll]
    for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        [unroll]
        for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
        {
            const bool at = i == c && slot == k;
            words0 = at ? s.extensionWords[c][k * MATERIALS_EXTENSION_SLOT_UNITS] : words0;
#if MATERIALS_EXTENSION_SLOT_UNITS > 1
            words1 = at ? s.extensionWords[c][k * MATERIALS_EXTENSION_SLOT_UNITS + 1u] : words1;
#endif
            strength = at ? s.extensionStrength[c][k] : strength;
#if MATERIALS_REGISTERED_EXTENSIONS
            kind = at ? MaterialsExtensionListKind(s.extensionList[c], k) : kind;
#endif
        }
    }
}

#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
// Closure i's frame: SlabMakeFrame of its normal, turned by its Frame extension when it has one (applied before the closure's local
// frame, so every extension on it reads directions in the turned frame; closure kinds are isotropic, so its BSDF does not change).
SlabFrame MaterialsLightingClosureFrame(MaterialsLightingSurface s, uint i, SlabFrame frame)
{
    uint list = s.extensionList[0];
    [unroll]
    for (uint c = 1; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        list = i == c ? s.extensionList[c] : list;
    }
    [unroll]
    for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
    {
        const uint kind = MaterialsExtensionListKind(list, k);
        [branch]
        if (k < MaterialsExtensionListCount(list) && SlabExtensionKindInterface(kind) == SLAB_EXTENSION_INTERFACE_FRAME)
        {
            uint4 words0;
            uint4 words1;
            float strength;
            uint slotKind;
            MaterialsLightingExtensionSlot(s, i, k, words0, words1, strength, slotKind);
            SlabSurfaceExtension e = SlabExtensionKindPayloadOf(kind, words0, words1);
            e.kind = kind;
            e.closure = i;
            e.strength = strength;
            frame = SlabExtensionKindTangentFrame(e, frame);
        }
    }
    return frame;
}
#endif

// Closure i's specular lobe as its Frame extension shapes it (OP10.1): the turned frame and the GGX alphas along its t and b,
// the extension's LobeAlphas at its strength (alpha + strength (alphas - alpha)). False, with the closure's own frame and alpha,
// for a closure without a Frame extension (or not a Slab closure, whose lighting takes no typed factor). Path tracing samples
// this lobe's visible normals (surfaceSampling.hlsli); image-based light filters along its major axis.
bool MaterialsLightingClosureLobe(MaterialsLightingSurface s, uint i, out SlabFrame frame, out float2 alphas)
{
    const SlabSurfaceClosure closure = MaterialsLightingClosureAt(s, i);
    frame = SlabMakeFrame(closure.normal);
    const float alpha = SlabRoughnessToAlpha(SlabClosureKindShape(closure).roughness);
    alphas = alpha.xx;
    bool shaped = false;
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
    [branch]
    if (closure.kind == SLAB_CLOSURE_KIND_SLAB)
    {
        uint list = s.extensionList[0];
        [unroll]
        for (uint c = 1; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
        {
            list = i == c ? s.extensionList[c] : list;
        }
        [unroll]
        for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
        {
            const uint kind = MaterialsExtensionListKind(list, k);
            [branch]
            if (k < MaterialsExtensionListCount(list) && SlabExtensionKindInterface(kind) == SLAB_EXTENSION_INTERFACE_FRAME)
            {
                uint4 words0;
                uint4 words1;
                float strength;
                uint slotKind;
                MaterialsLightingExtensionSlot(s, i, k, words0, words1, strength, slotKind);
                SlabSurfaceExtension e = SlabExtensionKindPayloadOf(kind, words0, words1);
                e.kind = kind;
                e.closure = i;
                e.strength = strength;
                frame = SlabExtensionKindTangentFrame(e, frame);
                alphas = alpha + saturate(strength) * (SlabExtensionKindLobeAlphas(e, alpha) - alpha);
                shaped = true;
            }
        }
    }
#endif
    return shaped;
}

// Closure i as image-based light reads it (OP9.5d): a Slab closure with each of its Fresnel and Frame extensions
// baked into its F0, F90 and roughness by the kind's Bake, in list order, as MATERIALS_FIT_DROP_EXTENSION bakes one it drops. The
// split sum then takes the extension's directional average (the film's average F, the anisotropic lobe's RMS roughness) for its
// albedo and its prefiltered radiance. Distribution extensions keep the smooth lobe, as before; a Fuzz closure takes none.
// Without registered Fresnel or Frame kinds this is MaterialsLightingClosureAt.
SlabSurfaceClosure MaterialsLightingImageClosure(MaterialsLightingSurface s, uint i)
{
    SlabSurfaceClosure closure = MaterialsLightingClosureAt(s, i);
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
    [branch]
    if (closure.kind == SLAB_CLOSURE_KIND_SLAB)
    {
        uint list = s.extensionList[0];
        [unroll]
        for (uint c = 1; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
        {
            list = i == c ? s.extensionList[c] : list;
        }
        [unroll]
        for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
        {
            const uint kind = MaterialsExtensionListKind(list, k);
            [branch]
            if (k < MaterialsExtensionListCount(list) && SlabExtensionInterfaceShapesSpecular(SlabExtensionKindInterface(kind)))
            {
                uint4 words0;
                uint4 words1;
                float strength;
                uint slotKind;
                MaterialsLightingExtensionSlot(s, i, k, words0, words1, strength, slotKind);
                SlabSurfaceExtension e = SlabExtensionKindPayloadOf(kind, words0, words1);
                e.kind = kind;
                e.closure = i;
                e.strength = strength;
                closure = SlabExtensionKindBake(e, strength, closure);
            }
        }
    }
#endif
    return closure;
}

#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
// Whether closure i carries a Fresnel or Frame extension (its factor then scales the single-scattering lobe alone).
bool MaterialsLightingClosureTyped(MaterialsLightingSurface s, uint i)
{
    uint list = s.extensionList[0];
    [unroll]
    for (uint c = 1; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        list = i == c ? s.extensionList[c] : list;
    }
    bool typed = false;
    [unroll]
    for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
    {
        typed = typed || (k < MaterialsExtensionListCount(list) &&
            SlabExtensionInterfaceShapesSpecular(SlabExtensionKindInterface(MaterialsExtensionListKind(list, k))));
    }
    return typed;
}

// Closure i's f cos under its extensions' factor (a Slab closure with a Fresnel or Frame extension): the factor on the
// single-scattering lobe, the compensation lobe and the diffuse of the baked closure (MaterialsLightingImageClosure).
SlabSurfaceResponse MaterialsLightingClosureExtended(MaterialsLightingSurface s, uint i, float3 l, float3 v, float3 factor)
{
    SlabSurfaceResponse r = (SlabSurfaceResponse)0;
    const SlabSurfaceClosure closure = MaterialsLightingClosureAt(s, i);
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 ll = SlabToLocal(frame, l);
    const float3 vl = SlabToLocal(frame, v);
    if (closure.weight <= 0.0f || ll.z <= 0.0f || vl.z <= 0.0f)
    {
        return r;
    }
    r = SlabClosureSlabEvaluateExtended(closure, MaterialsLightingImageClosure(s, i), ll, vl, factor);
    r.diffuse *= ll.z;
    r.specular *= ll.z;
    return r;
}
#endif


// Closure i's directional albedo at muV for the image-based light's split sum; `image` is its MaterialsLightingImageClosure. A
// Fresnel kind's Bake matches the cosine-weighted average of its reflectance alone, so its directional albedo is wrong at a given
// view (a 400 nm film of ior 1.3 over F0 0.04, alpha 0.12: 0.0149 against 0.0266 at mu 0.97, 0.045 against 0.035 at 0.5).
// A Slab closure with Fresnel extensions takes its single-scattering albedo from its own F0 and F90,
// times each kind's image factor (its F over Schlick's over the reflected lobe: the thin film's filtered around the mirror
// direction, F82's from the table's pre-integrated term; OP10.1, OP10.2), and its compensation lobe
// and diffuse from `image`, the split SlabClosureSlabEvaluateExtended evaluates. The roughness is `image`'s (Frame kinds).
SlabSurfaceResponse MaterialsLightingImageAlbedo(MaterialsLightingSurface s, uint i, SlabSurfaceClosure image, float muV)
{
    SlabSurfaceResponse albedo = SlabClosureKindAlbedo(image, muV);
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
    [branch]
    if (image.kind == SLAB_CLOSURE_KIND_SLAB && muV > 0.0f)
    {
        const SlabClosure own = SlabClosureSlabParameters(MaterialsLightingClosureAt(s, i));
        const float imageRoughness = SlabClosureSlabRoughness(image);
        uint list = s.extensionList[0];
        [unroll]
        for (uint c = 1; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
        {
            list = i == c ? s.extensionList[c] : list;
        }
        float3 factor = 1.0f.xxx;
        bool fresnel = false;
        [unroll]
        for (uint k = 0; k < MATERIALS_EXTENSION_SLOTS; ++k)
        {
            const uint kind = MaterialsExtensionListKind(list, k);
            [branch]
            if (k < MaterialsExtensionListCount(list) && SlabExtensionKindInterface(kind) == SLAB_EXTENSION_INTERFACE_FRESNEL)
            {
                uint4 words0;
                uint4 words1;
                float strength;
                uint slotKind;
                MaterialsLightingExtensionSlot(s, i, k, words0, words1, strength, slotKind);
                SlabSurfaceExtension e = SlabExtensionKindPayloadOf(kind, words0, words1);
                e.kind = kind;
                e.closure = i;
                e.strength = strength;
                factor *= 1.0f + strength * (SlabExtensionKindImageFactor(e, own.f0, own.f90, muV, imageRoughness) - 1.0f);
                fresnel = true;
            }
        }
        [branch]
        if (fresnel)
        {
            const SlabClosure baked = SlabClosureSlabParameters(image);
            const float roughness = SlabClosureSlabRoughness(image);
            const SlabGgxAlbedo ggx = SlabLookupGgx(roughness, muV);
            const float3 multiple = SlabMultipleScatteringFresnel(baked.f0, baked.f90, SlabLookupGgxAverage(roughness)) * max(ggx.complement, 0.0f);
            albedo.specular = (own.f0 * ggx.a + own.f90 * ggx.b) * factor + multiple;
        }
    }
#endif
    return albedo;
}

// Extension `bit`'s factor on its closure's specular (bit: closure i = bit / MATERIALS_EXTENSION_SLOTS, slot k the rest), by its
// kind's interface (slabKinds.hlsli): Distribution 1 + strength (S(h) - 1), S the kind's Modulation; Fresnel (per channel)
// 1 + strength (F - 1), F its FresnelFactor at l . h over the closure's F0 (Shape's specular colour) and F90 (the Slab payload's,
// 1 for other kinds); Frame 1 + strength (M - 1), M its FrameModulation in the turned frame. One call site for every extension:
// the glint is some 5000 DXIL instructions, so a per-closure unrolled call would multiply it by the closure count.
MATERIALS_LIGHTING_FACTOR MaterialsLightingExtension(MaterialsLightingSurface s, uint bit, float3 l, float3 v)
{
    const uint i = bit / MATERIALS_EXTENSION_SLOTS;
    const uint slot = bit - i * MATERIALS_EXTENSION_SLOTS;
    const SlabSurfaceClosure closure = MaterialsLightingClosureAt(s, i);
    uint4 words0;
    uint4 words1;
    float strength;
    uint kind;
    MaterialsLightingExtensionSlot(s, i, slot, words0, words1, strength, kind);
    SlabFrame frame = SlabMakeFrame(closure.normal);
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
    frame = MaterialsLightingClosureFrame(s, i, frame);
#endif
    const float3 ll = SlabToLocal(frame, l);
    const float3 vl = SlabToLocal(frame, v);
    if (ll.z <= 0.0f || vl.z <= 0.0f)
    {
        return 1.0f;
    }
    const SlabClosureShape shape = SlabClosureKindShape(closure);
    const float roughness = shape.roughness;
    SlabSurfaceExtension e = SlabExtensionKindPayloadOf(kind, words0, words1);
    e.kind = kind;
    e.closure = i;
    e.strength = strength;
    const float3 h = normalize(ll + vl);
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
    const uint face = SlabExtensionKindInterface(kind);
    [branch]
    if (face == SLAB_EXTENSION_INTERFACE_FRESNEL)
    {
        const float3 f90 = closure.kind == SLAB_CLOSURE_KIND_SLAB ? closure.p2.rgb : 1.0f.xxx;
        const float3 f = SlabExtensionKindFresnelFactor(e, shape.specularColor, f90, saturate(dot(ll, h)));
        return 1.0f + strength * (f - 1.0f);
    }
    [branch]
    if (face == SLAB_EXTENSION_INTERFACE_FRAME)
    {
        const float m = SlabExtensionKindFrameModulation(e, roughness * roughness, ll, vl);
        return 1.0f + strength * (m - 1.0f);
    }
#endif
    const float modulation = SlabExtensionKindModulation(e, roughness * roughness, h, frame);
    return 1.0f + strength * (modulation - 1.0f);
}

#define MATERIALS_LIGHTING_NO_EXTENSION 0xFFFFFFFFu

// The bit (as MaterialsLightingExtension takes it) of closure i's Distribution extension, the glint (OP10.3, W136): its first
// in slot order; MATERIALS_LIGHTING_NO_EXTENSION without one. Without registered Fresnel or Frame kinds every extension is one.
uint MaterialsLightingDistributionBit(MaterialsLightingSurface s, uint i)
{
#if MATERIALS_REGISTERED_EXTENSIONS
    uint list = s.extensionList[0];
    [unroll]
    for (uint c = 1; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        list = i == c ? s.extensionList[c] : list;
    }
#endif
    uint bit = MATERIALS_LIGHTING_NO_EXTENSION;
    [unroll]
    for (uint k = MATERIALS_EXTENSION_SLOTS; k > 0u; --k)
    {
        const uint slot = k - 1u;
        const uint candidate = i * MATERIALS_EXTENSION_SLOTS + slot;
        bool distribution = (s.extensions & (1u << candidate)) != 0u;
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
        distribution = distribution && SlabExtensionKindInterface(MaterialsExtensionListKind(list, slot)) == SLAB_EXTENSION_INTERFACE_DISTRIBUTION;
#endif
        bit = distribution ? candidate : bit;
    }
    return bit;
}

// Every cover's tau(l) that some term needs (1 for the rest).
void MaterialsLightingCoverTransmission(MaterialsLightingSurface s, float3 l, out float3 tauL[MATERIALS_LIGHTING_MAX_CLOSURES])
{
    [unroll]
    for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        tauL[c] = (s.coverMask & (1u << c)) != 0u ? SlabCoverKindTransmission(s.covers[c], dot(s.covers[c].normal, l)) : 1.0f.xxx;
    }
}

// Every cover's transmission averaged over the cosine-weighted hemisphere, the integral of tau(mu) 2 mu over [0, 1]
// (SlabCoverKindMeanTransmission: the kind's own, or its Transmission at four Gauss-Legendre points, D176), for light that arrives
// from everywhere: the diffuse lobe's image-based light (OP9.5d). Its transmission at the normal kept nearly all of a fuzz's (A(1)
// is small where the mean, E_avg, is not), so a sheen brightened the base it covers in the environment.
// SlabSurfaceModel::AlbedoThroughput averages tau(L) over the lobe (the CPU twin). Not sqrt(MeanRoundTrip): a dielectric's
// crossing there takes T(1)^2, twice a refracted diffuse crossing's path.
void MaterialsLightingCoverMeanTransmission(MaterialsLightingSurface s, out float3 tauL[MATERIALS_LIGHTING_MAX_CLOSURES])
{
    [unroll]
    for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        float3 mean = 0.0f.xxx;
        [branch]
        if ((s.coverMask & (1u << c)) != 0u)
        {
            mean = SlabCoverKindMeanTransmission(s.covers[c]);
        }
        tauL[c] = (s.coverMask & (1u << c)) != 0u ? mean : 1.0f.xxx;
    }
}

// Closure i's attenuation A_i per lobe for light from l (its terms times every present cover's tau(l)), times its weight: the
// factor MaterialsLightingEvaluate puts on its BSDF. Constant i, or a run-time one (a select per term).
SlabSurfaceResponse MaterialsLightingTransfer(MaterialsLightingSurface s, uint i, float3 tauL[MATERIALS_LIGHTING_MAX_CLOSURES])
{
    SlabSurfaceResponse r = (SlabSurfaceResponse)0;
    [unroll]
    for (uint k = 0; k < MATERIALS_LIGHTING_MAX_CLOSURES; ++k)
    {
        [unroll]
        for (uint state = 0; state < (1u << k); ++state)
        {
            const uint slot = (1u << k) - 1u + state;
            float3 through = 1.0f.xxx;
            [unroll]
            for (uint c = 0; c < k; ++c)
            {
                through *= (state & (1u << c)) != 0u ? tauL[c] : 1.0f.xxx;
            }
            r.diffuse += k == i ? s.termDiffuse[slot] * through : 0.0f.xxx;
            r.specular += k == i ? s.termSpecular[slot] * through : 0.0f.xxx;
        }
    }
    const float w = MaterialsLightingClosureAt(s, i).weight;
    r.diffuse *= w;
    r.specular *= w;
    return r;
}

#if SLAB_SURFACE_TRANSMISSION
// Closure i's attenuation for its transmission lobe (OP10.4): the specular terms with every cover's tau(l) at 1 (light from
// below crosses none of the covers above), times its weight. SlabCore's TransmissionThroughput takes the same view-side chain.
float3 MaterialsLightingTransmissionTransfer(MaterialsLightingSurface s, uint i)
{
    float3 ones[MATERIALS_LIGHTING_MAX_CLOSURES];
    [unroll]
    for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        ones[c] = 1.0f.xxx;
    }
    return MaterialsLightingTransfer(s, i, ones).specular;
}
#endif

// f cos for one light, per lobe, every closure's attenuation A_i applied (N4).
SlabSurfaceResponse MaterialsLightingEvaluate(MaterialsLightingSurface s, float3 l, float3 v)
{
    float3 tauL[MATERIALS_LIGHTING_MAX_CLOSURES];
    MaterialsLightingCoverTransmission(s, l, tauL);
    MATERIALS_LIGHTING_FACTOR modulation[MATERIALS_LIGHTING_MAX_CLOSURES];
    [unroll]
    for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        modulation[c] = 1.0f;
    }
    uint extensions = s.extensions;
    [loop]
    while (extensions != 0u)
    {
        const uint bit = firstbitlow(extensions);
        extensions &= extensions - 1u;
        const MATERIALS_LIGHTING_FACTOR factor = MaterialsLightingExtension(s, bit, l, v);
        const uint c = bit / MATERIALS_EXTENSION_SLOTS;
        [unroll]
        for (uint k = 0; k < MATERIALS_LIGHTING_MAX_CLOSURES; ++k)
        {
#if MATERIALS_EXTENSION_SLOTS > 1
            modulation[k] = k == c ? modulation[k] * factor : modulation[k];
#else
            modulation[k] = k == c ? factor : modulation[k];
#endif
        }
    }
    SlabSurfaceResponse sum = (SlabSurfaceResponse)0;
    [unroll]
    for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
    {
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
        // A Slab closure with a Fresnel or Frame extension: the factor on its single-scattering lobe only, the compensation
        // lobe and the diffuse from the closure with those extensions baked (slabClosureSlab.hlsli SlabClosureSlabEvaluateExtended).
        [branch]
        if (s.closures[i].kind == SLAB_CLOSURE_KIND_SLAB && MaterialsLightingClosureTyped(s, i))
        {
            const SlabSurfaceResponse f = MaterialsLightingClosureExtended(s, i, l, v, modulation[i]);
            const SlabSurfaceResponse a = MaterialsLightingTransfer(s, i, tauL);
            sum.diffuse += f.diffuse * a.diffuse;
            sum.specular += f.specular * a.specular;
            continue;
        }
#endif
        const SlabSurfaceResponse f = MaterialsLightingClosure(s.closures[i], l, v);
        const SlabSurfaceResponse a = MaterialsLightingTransfer(s, i, tauL);
        sum.diffuse += f.diffuse * a.diffuse;
        sum.specular += f.specular * modulation[i] * a.specular;
    }
#if SLAB_SURFACE_TRANSMISSION
    // Transmission (OP10.4, OP10.5): the closures with a transmission lobe (s.transmitting; a pixel without one skips this), for l
    // below their horizon. Light from below crosses no cover on its side, so only the view side's attenuation and the weight
    // apply (MaterialsLightingTransmissionTransfer). No extension modulates it.
    [branch]
    if (s.transmitting != 0u)
    {
        [unroll]
        for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
        {
            [branch]
            if ((s.transmitting & (1u << i)) != 0u)
            {
                sum.transmission += MaterialsLightingClosureTransmission(MaterialsLightingClosureAt(s, i), l, v) * MaterialsLightingTransmissionTransfer(s, i);
            }
        }
    }
#endif
    return sum;
}

// The simple class: one Slab closure from the guide targets (SlabRecord.cpp DecodeSurface's simple branch), no tree.
SlabSurfaceClosure MaterialsSimpleClosure(float4 baseColorOpacity, float4 normalRoughness, float4 specularAo, float4 emissive)
{
    const float l = length(normalRoughness.xyz);
    const float3 n = l > 0.0f ? normalRoughness.xyz / l : float3(0.0f, 0.0f, 1.0f);
    const float3 f0 = specularAo.rgb * specularAo.rgb;
    return SlabMakeSlabClosure(baseColorOpacity.rgb, normalRoughness.w, f0, emissive.w, saturate(f0 * 50.0f), n, 1.0f, SLAB_SURFACE_NO_COVER);
}

SlabSurfaceResponse MaterialsLightingSimple(SlabSurfaceClosure closure, float3 l, float3 v)
{
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 ll = SlabToLocal(frame, l);
    const float3 vl = SlabToLocal(frame, v);
    SlabSurfaceResponse r = (SlabSurfaceResponse)0;
    if (ll.z > 0.0f && vl.z > 0.0f)
    {
        r = SlabClosureKindEvaluateLocal(closure, ll, vl);
        r.diffuse *= ll.z;
        r.specular *= ll.z;
    }
    return r;
}

#endif // MATERIALS_SURFACE_LIGHTING_HLSLI
