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
// The per-pixel part runs once (MaterialsLightingPrepare): every (closure, state) term with P and the view-side product
// P prod tau_c(V) g_c per lobe. Per light (MaterialsLightingEvaluate): each closure's BSDF through the kind dispatch
// (slabKinds.hlsli), each cover leaf's tau(L), and one product per term. 4 closures give at most 15 terms.
//
// MaterialsFormEmissionAt(form, V) is N8's attenuated emission for any form size: the kernel folds it before the fit.
//
// The includer defines the table loaders (slabTables.hlsli). Class specializations size the form: simple pixels use
// MaterialsLightingSimple alone; small ones (2 closures, 1 cover) compile with MATERIALS_FORM_MAX_CLOSURES 2.

#include "MaterialsShaders/include/surfaceForm.hlsli"
#include "MaterialsShaders/include/surfaceKinds.hlsli"

#if MATERIALS_FORM_MAX_CLOSURES < 4
#define MATERIALS_LIGHTING_MAX_CLOSURES MATERIALS_FORM_MAX_CLOSURES
#else
#define MATERIALS_LIGHTING_MAX_CLOSURES 4
#endif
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
    if (f.root < 0)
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

// --- Lighting --------------------------------------------------------------------------------------------------------------

struct MaterialsLightingSurface
{
    SlabSurfaceClosure closures[MATERIALS_LIGHTING_MAX_CLOSURES]; // weight 0: absent
    SlabSurfaceCover covers[MATERIALS_LIGHTING_MAX_CLOSURES];     // each closure's interface as a cover
    uint glint;                                                   // closure mask with a glint variant
    SlabSurfaceVariant variants[MATERIALS_LIGHTING_MAX_CLOSURES];
    float glintStrength[MATERIALS_LIGHTING_MAX_CLOSURES];
    uint coverMask; // closures some term's state holds: their tau(L) is needed per light
    uint termCount;
    uint termClosure[MATERIALS_LIGHTING_MAX_TERMS];
    uint termState[MATERIALS_LIGHTING_MAX_TERMS];
    float3 termDiffuse[MATERIALS_LIGHTING_MAX_TERMS];  // P(S) prod tau_c(V) g_c, diffuse
    float3 termSpecular[MATERIALS_LIGHTING_MAX_TERMS]; // the same with the specular g
};

// The per-pixel part. The form's closures are nodes 0..closureCount-1, at most MATERIALS_LIGHTING_MAX_CLOSURES (a decoded form).
MaterialsLightingSurface MaterialsLightingPrepare(MaterialsForm f, float3 v)
{
    MaterialsLightingSurface s = (MaterialsLightingSurface)0;
    const MaterialsChainData d = MaterialsChainPrepare(f);
    float3 tauV[MATERIALS_LIGHTING_MAX_CLOSURES];
    [unroll]
    for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        const bool alive = c < f.closureCount && f.alive[c];
        const float w = alive ? f.weight[c] : 0.0f;
        s.closures[c] = MaterialsKindClosure(f.closures[c], w);
        s.covers[c] = MaterialsLeafCover(f.closures[c], w);
        s.glintStrength[c] = f.glintStrength[c];
        if (alive && (f.closures[c].flags & MATERIALS_CLOSURE_GLINT) != 0u && f.closures[c].kind != 1u)
        {
            s.glint |= 1u << c;
            s.variants[c] = SlabMakeGlintVariant(SlabDecodeGlint(f.glintWords[c]), c);
        }
        tauV[c] = SlabCoverKindTransmission(s.covers[c], dot(s.covers[c].normal, v));
    }
    [loop]
    for (uint i = 0; i < f.closureCount; ++i)
    {
        if (i >= MATERIALS_LIGHTING_MAX_CLOSURES || !f.alive[i] || !(f.weight[i] > 0.0f))
        {
            continue;
        }
        const uint tops = MaterialsChainTops(f, d, (int)i);
        uint present = tops;
        [loop]
        for (uint k = 0; k < (1u << MATERIALS_LIGHTING_MAX_CLOSURES); ++k)
        {
            const float probability = MaterialsChainProbability(f, d, (int)i, present);
            if (probability > 0.0f && s.termCount < MATERIALS_LIGHTING_MAX_TERMS)
            {
                SlabCoverScale g[MATERIALS_FORM_MAX_CLOSURES];
                MaterialsChainInterreflection(f, d, (int)i, tops, present, g);
                float3 dv = probability.xxx;
                float3 sv = probability.xxx;
                [unroll]
                for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
                {
                    if ((present & (1u << c)) != 0u)
                    {
                        dv *= tauV[c] * g[c].diffuse;
                        sv *= tauV[c] * g[c].specular;
                    }
                }
                s.termClosure[s.termCount] = i;
                s.termState[s.termCount] = present;
                s.termDiffuse[s.termCount] = dv;
                s.termSpecular[s.termCount] = sv;
                s.coverMask |= present;
                ++s.termCount;
            }
            if (present == 0u)
            {
                break;
            }
            present = (present - 1u) & tops;
        }
    }
    return s;
}

// One closure's BSDF times the cosine, in its own frame, without its glint variant (MaterialsLightingGlint applies it).
SlabSurfaceResponse MaterialsLightingClosure(MaterialsLightingSurface s, uint i, float3 l, float3 v)
{
    SlabSurfaceResponse r = (SlabSurfaceResponse)0;
    const SlabSurfaceClosure closure = s.closures[i];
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
    return r;
}

// The glint factor on closure i's specular: 1 + strength (S(h) - 1). One call site for every closure: the glint variant is
// some 5000 DXIL instructions, so a per-closure unrolled call would multiply it by the closure count.
float MaterialsLightingGlint(MaterialsLightingSurface s, uint i, float3 l, float3 v)
{
    const SlabSurfaceClosure closure = s.closures[i];
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 ll = SlabToLocal(frame, l);
    const float3 vl = SlabToLocal(frame, v);
    if (ll.z <= 0.0f || vl.z <= 0.0f)
    {
        return 1.0f;
    }
    const float roughness = SlabClosureKindShape(closure).roughness;
    const float modulation = SlabVariantKindModulation(s.variants[i], roughness * roughness, normalize(ll + vl));
    return 1.0f + s.glintStrength[i] * (modulation - 1.0f);
}

// f cos for one light, per lobe, every closure's attenuation A_i applied (N4).
SlabSurfaceResponse MaterialsLightingEvaluate(MaterialsLightingSurface s, float3 l, float3 v)
{
    float3 tauL[MATERIALS_LIGHTING_MAX_CLOSURES];
    SlabSurfaceResponse f[MATERIALS_LIGHTING_MAX_CLOSURES];
    float glint[MATERIALS_LIGHTING_MAX_CLOSURES];
    [unroll]
    for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        tauL[c] = (s.coverMask & (1u << c)) != 0u ? SlabCoverKindTransmission(s.covers[c], dot(s.covers[c].normal, l)) : 1.0f.xxx;
        f[c] = MaterialsLightingClosure(s, c, l, v);
        glint[c] = 1.0f;
    }
    uint glints = s.glint;
    [loop]
    while (glints != 0u)
    {
        const uint c = firstbitlow(glints);
        glints &= glints - 1u;
        glint[c] = MaterialsLightingGlint(s, c, l, v);
    }
    SlabSurfaceResponse sum = (SlabSurfaceResponse)0;
    [unroll]
    for (uint t = 0; t < MATERIALS_LIGHTING_MAX_TERMS; ++t)
    {
        if (t >= s.termCount)
        {
            break;
        }
        float3 through = 1.0f.xxx;
        [unroll]
        for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
        {
            through *= (s.termState[t] & (1u << c)) != 0u ? tauL[c] : 1.0f.xxx;
        }
        const uint i = s.termClosure[t];
        const float w = s.closures[i].weight;
        sum.diffuse += f[i].diffuse * s.termDiffuse[t] * through * w;
        sum.specular += f[i].specular * glint[i] * s.termSpecular[t] * through * w;
    }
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
