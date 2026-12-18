#ifndef MATERIALS_SURFACE_FIT_HLSLI
#define MATERIALS_SURFACE_FIT_HLSLI

// The budget fit on the GPU (docs/material/Materials_Fit.md; Materials_Surface_Gpu.md §4): SlabCore's SlabFit.cpp formula for
// formula, over the slab tables, on a MaterialsForm. The compiler plans; this file applies a plan: a list of ops, each
//     MATERIALS_FIT_OP(kind, first, second) = kind | first << 8 | second << 16
// with kind one of MATERIALS_FIT_MERGE, _FOLD, _SINK, _DROP_EXTENSION, _TO_SLAB and node ids as SlabFit.h FitOp has them. The
// generated program file holds its plans as such arrays (MaterialHlsl.h); MaterialsFitApplyOp runs one op.
//
// Where the CPU fit has no normals (its forms carry a basis id), the GPU merges them: two closures of one normal keep it; two
// of different normals take the weighted mean direction and widen the roughness by its shortening (SlabFit.h MergeNormals,
// Toksvig), before the averages are matched. A fold keeps the base's normal. Extensions merge as SlabFit.h MergeExtensions.
//
// Also here: the pending Parameter-mode merges of the generated surface (MaterialsFitPendingMerge), the generic fit
// operations' closure math (MaterialsFitMergeClosures, MaterialsFitToSlab, MaterialsFitFoldCover). MatchDiffuse is closed form:
// the average diffuse albedo is rho F (1 - s) / (1 - rho (1 - F)), so rho = t / ((1 - s) F + t (1 - F)).

#include "MaterialsShaders/include/surfaceForm.hlsli"
#include "MaterialsShaders/include/surfaceKinds.hlsli"

#define MATERIALS_FIT_MERGE 0u
#define MATERIALS_FIT_FOLD 1u
#define MATERIALS_FIT_SINK 2u
#define MATERIALS_FIT_DROP_EXTENSION 3u
#define MATERIALS_FIT_TO_SLAB 4u
#define MATERIALS_FIT_OP(kind, first, second) ((kind) | ((first) << 8) | ((second) << 16))

// The fit's quadrature and iteration counts (SlabFit.cpp FoldCover, ToSlab; MergeFuzzParameters bisects to float precision).
#define MATERIALS_FIT_FOLD_STEPS 32

// MATERIALS_FIT_TRACE(value): a host's hook for the fit's intermediate values (MaterialsSurfaceGpuTests'
// MATERIALS_SURFACE_FIT_TRACE compares devices with it). Empty by default.
#ifndef MATERIALS_FIT_TRACE
#define MATERIALS_FIT_TRACE(value)
#endif
#define MATERIALS_FIT_TRACE3(v) MATERIALS_FIT_TRACE((v).x); MATERIALS_FIT_TRACE((v).y); MATERIALS_FIT_TRACE((v).z)
#define MATERIALS_FIT_TO_SLAB_ITERATIONS 24
#define MATERIALS_FIT_FUZZ_BISECTIONS 24

// --- Closure math ---------------------------------------------------------------------------------------------------------

// a / b clamped to [0, 1] for b > 0, exactly 1 when a >= b. GPU division is approximate (D3D allows 2.5 ulp): on NVIDIA x / x
// gave 0.99999994, so a top covering all of its layer left a base of weight 1e-8 beside it, whose transmittance then made the
// next fold's opaque top transmit (Materials_Cutover.md, "The fit on hardware").
float MaterialsFitFraction(float a, float b)
{
    return a >= b ? 1.0f : saturate(a / b);
}

SlabSurfaceClosure MaterialsFitKindClosure(MaterialsClosure c) { return MaterialsKindClosure(c, 1.0f); }
SlabSurfaceResponse MaterialsFitAverageLobes(MaterialsClosure c) { return SlabClosureKindAverageAlbedo(MaterialsFitKindClosure(c)); }
SlabSurfaceResponse MaterialsFitDirectionalLobes(MaterialsClosure c, float mu) { return SlabClosureKindAlbedo(MaterialsFitKindClosure(c), mu); }

bool MaterialsFitHasMedium(MaterialsClosure c) { return (c.flags & MATERIALS_CLOSURE_MEDIUM) != 0u; }
bool MaterialsFitTransmits(MaterialsClosure c) { return MaterialsFitHasMedium(c) || c.kind == 1u; }

float3 MaterialsFitSpecularAverage(MaterialsClosure c) { return SlabSpecularAverage(saturate(c.f0), saturate(c.f90), c.roughness); }

// SlabFit.cpp SpecularTerms: a specular albedo E = a F0 + b F90 + c F_ms(F_avg) at one mu (a, b the albedo split, c = 1 - Ess)
// or on average (A, B, 1 - E_avg), with 1 - E_avg.
struct MaterialsFitSpecularTerms
{
    float a;
    float b;
    float complement;
    float averageComplement;
};

MaterialsFitSpecularTerms MaterialsFitDirectionalTerms(float roughness, float mu)
{
    const SlabGgxAlbedo g = SlabLookupGgx(roughness, mu);
    const SlabGgxAlbedo average = SlabLookupGgxAverage(roughness);
    MaterialsFitSpecularTerms m;
    m.a = g.a;
    m.b = g.b;
    m.complement = max(g.complement, 0.0f);
    m.averageComplement = saturate(average.complement);
    return m;
}

MaterialsFitSpecularTerms MaterialsFitAverageTerms(float roughness)
{
    const SlabGgxAlbedo average = SlabLookupGgxAverage(roughness);
    MaterialsFitSpecularTerms m;
    m.a = average.a;
    m.b = average.b;
    m.averageComplement = saturate(average.complement);
    m.complement = m.averageComplement;
    return m;
}

float3 MaterialsFitSpecularAlbedo(float3 f0, float3 f90, SlabGgxAlbedo g, SlabGgxAlbedo average)
{
    SlabClosure c;
    c.diffuseAlbedo = 0.0f.xxx;
    c.f0 = f0;
    c.f90 = f90;
    c.alpha = 0.0f;
    c.diffuseRoughness = 0.0f;
    return SlabSpecularAlbedo(c, g, average);
}

// SlabFit.cpp SetTransmittance: the medium flag and the leaf transmittance T, crossed over the closure's crossing (1 m where
// it is crossed over none).
void MaterialsFitSetTransmittance(inout MaterialsClosure c, bool medium, float3 transmittance)
{
    c.flags = medium ? (c.flags | MATERIALS_CLOSURE_MEDIUM) : (c.flags & ~MATERIALS_CLOSURE_MEDIUM);
    if (!medium)
    {
        return;
    }
    const float d = c.crossing > 0.0f ? c.crossing : 1.0f;
    c.crossing = d;
    c.mediumDistance = d;
    c.mediumTransmittance = saturate(transmittance);
}

// SlabFit.cpp FresnelAverageRoot: the F_avg u where p - q u = k u^2 / (1 - e u) (k = c E_avg, e = 1 - E_avg), the root that
// tends to p / q, as 2 p / ((p e + q) + sqrt((p e - q)^2 + 4 k p)), which keeps its digits in float. The denominator is
// returned so a caller can take `otherwise` where it vanishes.
float3 MaterialsFitFresnelAverageRoot(float3 p, float q, float k, float e, out float3 denominator)
{
    denominator = (p * e + q) + sqrt(max((p * e - q) * (p * e - q) + 4.0f * k * p, 0.0f));
    return 2.0f * p / max(denominator, 1.0e-30f);
}

// SlabFit.cpp SolveF90: E = goal with F0 given, solved for F90 (= 21 F_avg - 20 F0).
float3 MaterialsFitSolveF90(MaterialsFitSpecularTerms m, float3 f0, float3 goal, float3 otherwise)
{
    float3 denominator;
    const float3 u = MaterialsFitFresnelAverageRoot(goal - m.a * f0 + 20.0f * m.b * f0, 21.0f * m.b, m.complement * (1.0f - m.averageComplement),
        m.averageComplement, denominator);
    return select(denominator > 1.0e-12f, 21.0f * u - 20.0f * f0, otherwise);
}

// SlabFit.cpp SolveF0: E = goal with F90 given, solved for F0 (= (21 F_avg - F90) / 20).
float3 MaterialsFitSolveF0(MaterialsFitSpecularTerms m, float3 f90, float3 goal, float3 otherwise)
{
    float3 denominator;
    const float3 u = MaterialsFitFresnelAverageRoot(goal + m.a * f90 / 20.0f - m.b * f90, 21.0f * m.a / 20.0f, m.complement * (1.0f - m.averageComplement),
        m.averageComplement, denominator);
    return select(denominator > 1.0e-12f, (21.0f * u - f90) / 20.0f, otherwise);
}

// SlabFit.cpp MatchSpecular: the specular average to `target` per channel with F90 free; where F90 leaves [0, 1] it is
// clamped and F0 solved.
void MaterialsFitMatchSpecular(inout MaterialsClosure c, float3 target)
{
    const MaterialsFitSpecularTerms m = MaterialsFitAverageTerms(c.roughness);
    const float3 goal = saturate(target);
    const float3 f0 = saturate(c.f0);
    float3 f90 = MaterialsFitSolveF90(m, f0, goal, saturate(c.f90));
    const bool3 outside = f90 != saturate(f90);
    f90 = saturate(f90);
    c.f0 = select(outside, saturate(MaterialsFitSolveF0(m, f90, goal, f0)), f0);
    c.f90 = f90;
}

// SlabFit.cpp MatchDiffuse in closed form (the CPU bisects the same monotone function).
void MaterialsFitMatchDiffuse(inout MaterialsClosure c, float3 specularAverage, float3 target)
{
    const float fon = SlabFonAverage(saturate(c.diffuseRoughness));
    const float3 s = saturate(specularAverage);
    const float3 t = max(target, 0.0f);
    const float3 denominator = (1.0f - s) * fon + t * (1.0f - fon);
    c.diffuseAlbedo = select(t > 0.0f, saturate(t / max(denominator, 1.0e-30f)), 0.0f.xxx);
}

void MaterialsFitMatchAverages(inout MaterialsClosure c, float3 diffuse, float3 specular)
{
    MaterialsFitMatchSpecular(c, specular);
    MaterialsFitMatchDiffuse(c, MaterialsFitSpecularAverage(c), diffuse);
}

// SlabFit.cpp MergeSlabParameters, the roughness widened by `widen` in alpha^2 (two normals' spread; 0 for one normal); la and
// lb the average lobe albedos kept (the inputs' own before ToSlab).
MaterialsClosure MaterialsFitMergeSlabParameters(MaterialsClosure a, MaterialsClosure b, float wa, float wb, float widen, SlabSurfaceResponse la,
    SlabSurfaceResponse lb)
{
    const float s = wa + wb;
    MaterialsClosure p = a;
    p.kind = 0u;
    MaterialsClearRecord(p);
    p.diffuseAlbedo = (a.diffuseAlbedo * wa + b.diffuseAlbedo * wb) / s;
    p.f0 = (a.f0 * wa + b.f0 * wb) / s;
    p.f90 = (a.f90 * wa + b.f90 * wb) / s;
    p.diffuseRoughness = (a.diffuseRoughness * wa + b.diffuseRoughness * wb) / s;
    p.emission = (a.emission * wa + b.emission * wb) / s;
    const float ra = a.roughness * a.roughness;
    const float rb = b.roughness * b.roughness;
    const float alpha2 = (ra * ra * wa + rb * rb * wb) / s;
    p.roughness = sqrt(sqrt(widen > 0.0f ? min(alpha2 + widen, 1.0f) : alpha2));
    MaterialsFitMatchAverages(p, (la.diffuse * wa + lb.diffuse * wb) / s, (la.specular * wa + lb.specular * wb) / s);
    return p;
}

// SlabFit.cpp MergeFuzzParameters.
MaterialsClosure MaterialsFitMergeFuzzParameters(MaterialsClosure a, MaterialsClosure b, float wa, float wb)
{
    const float s = wa + wb;
    MaterialsClosure p = a;
    p.diffuseAlbedo = (saturate(a.diffuseAlbedo) * wa + saturate(b.diffuseAlbedo) * wb) / s;
    const float ra = saturate(a.roughness);
    const float rb = saturate(b.roughness);
    const float goal = (SlabLookupFuzz(ra, 1.0f).w * wa + SlabLookupFuzz(rb, 1.0f).w * wb) / s;
    float lo = min(ra, rb);
    float hi = max(ra, rb);
    const bool rising = SlabLookupFuzz(hi, 1.0f).w >= SlabLookupFuzz(lo, 1.0f).w;
    [loop]
    for (uint it = 0; it < MATERIALS_FIT_FUZZ_BISECTIONS; ++it)
    {
        const float mid = 0.5f * (lo + hi);
        if ((SlabLookupFuzz(mid, 1.0f).w < goal) == rising)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }
    p.roughness = 0.5f * (lo + hi);
    const float3 target = (MaterialsFitAverageLobes(a).specular * wa + MaterialsFitAverageLobes(b).specular * wb) / s;
    const float average = SlabFuzzAverage(p.roughness);
    p.diffuseAlbedo = average > 1.0e-12f ? saturate(target / average) : p.diffuseAlbedo;
    return p;
}

// SlabFit.cpp ToSlab: a closure of another kind as the Slab matching its normal-incidence albedos and specular average.
MaterialsClosure MaterialsFitToSlab(MaterialsClosure c)
{
    if (c.kind == 0u)
    {
        return c;
    }
    const SlabSurfaceClosure k = MaterialsFitKindClosure(c);
    const float roughness = clamp(SlabClosureKindShape(k).roughness, SLAB_MIN_ROUGHNESS, 1.0f);
    const SlabSurfaceResponse normal = SlabClosureKindAlbedo(k, 1.0f);
    const float3 average = SlabClosureKindAverageAlbedo(k).specular;
    const MaterialsFitSpecularTerms m1 = MaterialsFitDirectionalTerms(roughness, 1.0f);
    const MaterialsFitSpecularTerms m = MaterialsFitAverageTerms(roughness);

    MaterialsClosure result = c;
    result.kind = 0u;
    result.flags = c.flags & ~MATERIALS_CLOSURE_MEDIUM;
    MaterialsClearRecord(result);
    result.roughness = roughness;
    result.diffuseRoughness = 0.0f;
    result.mediumTransmittance = 1.0f.xxx;
    result.mediumDistance = 1.0f;
    const float3 s1 = saturate(normal.specular);
    const float3 savg = saturate(average);
    float3 f0 = s1;
    float3 f90 = s1;
    [loop]
    for (uint it = 0; it < MATERIALS_FIT_TO_SLAB_ITERATIONS; ++it)
    {
        // f0 a1 + f90 b1 + (1 - Ess(1)) F_ms = s1
        f0 = saturate(MaterialsFitSolveF0(m1, f90, s1, 0.0f.xxx));
        // f0 A + f90 B + (1 - E_avg) F_ms = savg, capped by the normal incidence's own F90 where F0 is 0 (SlabFit.cpp ToSlab)
        const float3 cap = select(f0 <= 0.0f, MaterialsFitSolveF90(m1, 0.0f.xxx, s1, 1.0f.xxx), 1.0f.xxx);
        f90 = saturate(min(MaterialsFitSolveF90(m, f0, savg, f0), cap));
    }
    result.f0 = f0;
    result.f90 = f90;
    const float3 spec1 = MaterialsFitSpecularAlbedo(saturate(f0), saturate(f90), SlabLookupGgx(roughness, 1.0f), SlabLookupGgxAverage(roughness));
    const float fon1 = SlabLookupFon(0.0f, 1.0f);
    result.diffuseAlbedo = saturate(normal.diffuse / max(fon1 * (1.0f - spec1), 1.0e-6f));
    // Never more diffuse on average than the kind (SlabFit.cpp ToSlab).
    MaterialsClosure averaged = result;
    MaterialsFitMatchDiffuse(averaged, MaterialsFitSpecularAverage(result), SlabClosureKindAverageAlbedo(k).diffuse);
    result.diffuseAlbedo = min(result.diffuseAlbedo, averaged.diffuseAlbedo);
    if (c.kind == 1u)
    {
        MaterialsFitSetTransmittance(result, true, 1.0f.xxx);
    }
    else if (MaterialsFitHasMedium(c))
    {
        MaterialsFitSetTransmittance(result, true, MaterialsKindLeafTransmittance(c));
    }
    return result;
}

// SlabFit.cpp MergeClosures (weights in .weight); `widen` as MaterialsFitMergeSlabParameters.
MaterialsClosure MaterialsFitMergeClosures(MaterialsClosure a, MaterialsClosure b, float widen)
{
    const float wa = max(a.weight, 0.0f);
    const float wb = max(b.weight, 0.0f);
    if (wb <= 0.0f)
    {
        MaterialsClosure result = a;
        result.weight = wa;
        return result;
    }
    if (wa <= 0.0f)
    {
        MaterialsClosure result = b;
        result.weight = wb;
        return result;
    }
    const float s = wa + wb;
    MaterialsClosure result = a;
    result.weight = s;
    result.crossing = max(a.crossing, b.crossing);
    if (a.kind == 1u && b.kind == 1u)
    {
        const MaterialsClosure p = MaterialsFitMergeFuzzParameters(a, b, wa, wb);
        result.diffuseAlbedo = p.diffuseAlbedo;
        result.roughness = p.roughness;
        return result;
    }
    const MaterialsClosure sa = MaterialsFitToSlab(a);
    const MaterialsClosure sb = MaterialsFitToSlab(b);
    const MaterialsClosure p = MaterialsFitMergeSlabParameters(sa, sb, wa, wb, widen, MaterialsFitAverageLobes(a), MaterialsFitAverageLobes(b));
    result.kind = 0u;
    MaterialsClearRecord(result);
    result.flags = (result.flags & ~MATERIALS_CLOSURE_MEDIUM) | (p.flags & MATERIALS_CLOSURE_MEDIUM);
    result.diffuseAlbedo = p.diffuseAlbedo;
    result.f0 = p.f0;
    result.f90 = p.f90;
    result.roughness = p.roughness;
    result.diffuseRoughness = p.diffuseRoughness;
    result.emission = p.emission;
    result.mediumTransmittance = p.mediumTransmittance;
    result.mediumDistance = p.mediumDistance;
    const float3 transmittance = (MaterialsKindLeafTransmittance(a) * wa + MaterialsKindLeafTransmittance(b) * wb) / s;
    MaterialsFitSetTransmittance(result, MaterialsFitHasMedium(sa) || MaterialsFitHasMedium(sb), transmittance);
    return result;
}

// SlabFit.cpp FoldCover with FoldRoughness::EnergyWeighted: `top` over `base`, the Layer of weight layerWeight, the base's
// cluster present basePresence of it and this base's share of the top's uncovered remainder baseShare.
MaterialsClosure MaterialsFitFoldCover(MaterialsClosure top, MaterialsClosure base, float layerWeight, float basePresence, float baseShare)
{
    if (top.weight <= 0.0f || layerWeight <= 0.0f)
    {
        return base;
    }
    const float ft = MaterialsFitFraction(top.weight, layerWeight);
    const float coatMass = ft * base.weight;
    const float baseMass = (1.0f - ft) * base.weight;
    const float topMass = top.weight * (1.0f - saturate(basePresence)) * baseShare;

    const float3 tTop = MaterialsKindLeafTransmittance(top);
    const float3 tBase = MaterialsKindLeafTransmittance(base);
    const MaterialsClosure st = MaterialsFitToSlab(top);
    const MaterialsClosure sb = MaterialsFitToSlab(base);

    // The top as a cover (the leaf cover of the normal form: a fuzz, a registered kind's own cover role, else its interface over
    // its medium; SlabKinds.cpp MakeClosureCover).
    SlabSurfaceCover cover;
    if (top.kind == 1u)
    {
        cover = SlabMakeFuzzCover(saturate(top.diffuseAlbedo), saturate(top.roughness), top.normal, 1.0f, 1.0f, SLAB_SURFACE_NO_COVER);
    }
    else
    {
        cover = SlabMakeDielectricCover(MaterialsFitHasMedium(top) ? tTop : 0.0f.xxx, top.roughness, top.f0, top.f90, top.normal, 1.0f, 1.0f, 1.0f);
#if SLAB_REGISTERED_CLOSURE_KIND_COUNT > 0
        if (MaterialsKindIsRegisteredClosure(top.kind))
        {
            const SlabSurfaceCover own = MaterialsLeafCover(top, 1.0f);
            if (own.kind != SLAB_COVER_KIND_DIELECTRIC)
            {
                cover = own;
            }
        }
#endif
    }
    const float3 tau = SlabCoverKindTransmission(cover, 1.0f);
    const float3 twice = tau * tau;
    const SlabSurfaceResponse below = MaterialsFitAverageLobes(base);
    const SlabCoverScale g = SlabCoverKindInterreflection(cover, below.diffuse, below.specular);
    MATERIALS_FIT_TRACE(1000.0f);
    MATERIALS_FIT_TRACE(ft);
    MATERIALS_FIT_TRACE(coatMass);
    MATERIALS_FIT_TRACE(baseMass);
    MATERIALS_FIT_TRACE(topMass);
    MATERIALS_FIT_TRACE3(tau);
    MATERIALS_FIT_TRACE3(below.diffuse);
    MATERIALS_FIT_TRACE3(below.specular);
    MATERIALS_FIT_TRACE3(g.diffuse);
    MATERIALS_FIT_TRACE3(g.specular);
    MATERIALS_FIT_TRACE3(st.diffuseAlbedo);
    MATERIALS_FIT_TRACE3(sb.diffuseAlbedo);
    MATERIALS_FIT_TRACE(sb.diffuseRoughness);

    MaterialsClosure coat = sb;
    coat.normal = base.normal;
    coat.diffuseAlbedo = saturate(st.diffuseAlbedo + sb.diffuseAlbedo * twice * g.diffuse);
    coat.f0 = saturate(st.f0 + sb.f0 * twice * g.specular);
    coat.f90 = saturate(st.f90 + sb.f90 * twice * g.specular);
    coat.emission = st.emission + sb.emission * tau;
    const bool opaqueTop = max(tau.x, max(tau.y, tau.z)) <= 0.0f;
    if (opaqueTop)
    {
        coat = st; // an opaque top hides the base
        coat.normal = base.normal;
    }
    else
    {
        const float et = SlabLuminance(MaterialsFitSpecularAlbedo(saturate(st.f0), saturate(st.f90), SlabLookupGgx(st.roughness, 1.0f), SlabLookupGgxAverage(st.roughness)));
        const float eb = SlabLuminance(MaterialsFitSpecularAlbedo(saturate(sb.f0), saturate(sb.f90), SlabLookupGgx(sb.roughness, 1.0f), SlabLookupGgxAverage(sb.roughness)) * twice * g.specular);
        const float rt = st.roughness * st.roughness;
        const float rb = sb.roughness * sb.roughness;
        const float sum = et + eb;
        coat.roughness = sum > 1.0e-12f ? sqrt(sqrt((et * rt * rt + eb * rb * rb) / sum)) : st.roughness;

        // The layered averages by quadrature over the view (weight 2 mu dmu).
        float3 meanTau = 0.0f.xxx;
        float3 specular = 0.0f.xxx;
        float3 diffuse = 0.0f.xxx;
        [loop]
        for (uint k = 0; k < MATERIALS_FIT_FOLD_STEPS; ++k)
        {
            const float mu = ((float)k + 0.5f) / (float)MATERIALS_FIT_FOLD_STEPS;
            const float weight = 2.0f * mu / (float)MATERIALS_FIT_FOLD_STEPS;
            const float3 tm = SlabCoverKindTransmission(cover, mu);
            const SlabSurfaceResponse b = MaterialsFitDirectionalLobes(base, mu);
            meanTau += tm * weight;
            specular += tm * tm * b.specular * weight;
            diffuse += tm * b.diffuse * weight;
        }
        const SlabSurfaceResponse topAverage = MaterialsFitAverageLobes(st);
        MATERIALS_FIT_TRACE(1001.0f);
        MATERIALS_FIT_TRACE(et);
        MATERIALS_FIT_TRACE(eb);
        MATERIALS_FIT_TRACE(coat.roughness);
        MATERIALS_FIT_TRACE3(meanTau);
        MATERIALS_FIT_TRACE3(specular);
        MATERIALS_FIT_TRACE3(diffuse);
        MATERIALS_FIT_TRACE3(topAverage.specular);
        MaterialsFitMatchAverages(coat, diffuse * meanTau * g.diffuse, topAverage.specular + specular * g.specular);
    }
    MATERIALS_FIT_TRACE(1002.0f);
    MATERIALS_FIT_TRACE3(coat.diffuseAlbedo);
    MATERIALS_FIT_TRACE3(coat.f0);
    MATERIALS_FIT_TRACE3(coat.f90);
    MATERIALS_FIT_TRACE(coat.diffuseRoughness);
    coat.crossing = base.crossing;
    MaterialsFitSetTransmittance(coat, MaterialsFitTransmits(top) && MaterialsFitTransmits(base), tTop * tBase);
    coat.weight = coatMass;

    MaterialsClosure baseAlone = sb;
    baseAlone.crossing = base.crossing;
    MaterialsFitSetTransmittance(baseAlone, MaterialsFitTransmits(base), tBase);
    baseAlone.weight = baseMass;

    MaterialsClosure topAlone = st;
    topAlone.normal = base.normal;
    topAlone.crossing = base.crossing;
    MaterialsFitSetTransmittance(topAlone, MaterialsFitTransmits(top), tTop);
    topAlone.weight = topMass;

    MaterialsClosure result = MaterialsFitMergeClosures(MaterialsFitMergeClosures(coat, baseAlone, 0.0f), topAlone, 0.0f);
    result.normal = base.normal;
    return result;
}

// A pending Parameter-mode merge of the generated surface (MaterialHlsl.h HlslMerge): `target` keeps its own parameters until
// here; `source` is the other side, m its blend weight. The generated code already blended the normal and the extensions'
// inputs (the glint's, registered extensions' parameters): the target keeps its extensions.
void MaterialsFitPendingMerge(inout MaterialsClosure target, MaterialsClosure source, float m)
{
    if (m >= 1.0f)
    {
        target.diffuseAlbedo = source.diffuseAlbedo;
        target.f0 = source.f0;
        target.f90 = source.f90;
        target.roughness = source.roughness;
        target.diffuseRoughness = source.diffuseRoughness;
        target.emission = source.emission;
        target.mediumTransmittance = source.mediumTransmittance;
        target.mediumDistance = source.mediumDistance;
        target.flags = (target.flags & ~MATERIALS_CLOSURE_MEDIUM) | (source.flags & MATERIALS_CLOSURE_MEDIUM);
    }
    else if (m > 0.0f)
    {
        MaterialsClosure x = target;
        x.weight = 1.0f - m;
        MaterialsClosure y = source;
        y.weight = m;
        y.crossing = target.crossing;
        const MaterialsClosure merged = MaterialsFitMergeClosures(x, y, 0.0f);
        const float crossing = target.crossing;
        const float weight = target.weight;
        const float3 normal = target.normal;
        const float4 glint = target.glint;
        const uint glintFlag = target.flags & MATERIALS_CLOSURE_GLINT;
#if MATERIALS_REGISTERED_EXTENSIONS
        const uint extensions = target.extensions;
        const MaterialsClosure parameters = target;
#endif
        target = merged;
        target.crossing = crossing;
        target.weight = weight;
        target.normal = normal;
        target.glint = glint;
        target.flags = (target.flags & ~MATERIALS_CLOSURE_GLINT) | glintFlag;
#if MATERIALS_REGISTERED_EXTENSIONS
        target.extensions = extensions;
        target.extensionParameters = parameters.extensionParameters;
#endif
    }
    MaterialsApplyFormRules(target);
}

// --- Tree operations (SlabFit.cpp FitTree) -----------------------------------------------------------------------------------

#if MATERIALS_REGISTERED_EXTENSIONS
// SlabFit.h MergeExtensions on closures i (a, weight wi) and j (b, wj) of the form, into closure i (merged): a kind both carry
// keeps a's payload at the area-weighted strength; a kind one carries keeps its payload at its strength times its share. In a's
// order, then b's; past two the lightest goes (among equals, the last). A zero weight takes the other side whole.
void MaterialsFitMergeExtensions(inout MaterialsForm f, int i, int j, MaterialsClosure a, MaterialsClosure b, float wi, float wj,
    inout MaterialsClosure merged)
{
    const uint la = MaterialsClosureExtensionList(a);
    const uint lb = MaterialsClosureExtensionList(b);
    uint4 wordsA[MATERIALS_EXTENSION_UNITS] = f.extensionWords[i];
    uint4 wordsB[MATERIALS_EXTENSION_UNITS] = f.extensionWords[j];
    float strengthA[MATERIALS_EXTENSION_SLOTS] = f.extensionStrength[i];
    float strengthB[MATERIALS_EXTENSION_SLOTS] = f.extensionStrength[j];
    if (wj <= 0.0f)
    {
        MaterialsClosureSetExtensionList(merged, la);
        return;
    }
    if (wi <= 0.0f)
    {
        MaterialsClosureSetExtensionList(merged, lb);
        f.extensionWords[i] = wordsB;
        f.extensionStrength[i] = strengthB;
        return;
    }
    const float s = wi + wj;
    // Candidates: a's slots, then b's whose kind a lacks (slot 2 + k).
    uint kinds[4];
    float strengths[4];
    bool present[4];
    [unroll]
    for (uint k = 0; k < 2u; ++k)
    {
        const bool inA = k < MaterialsExtensionListCount(la) && k < MATERIALS_EXTENSION_SLOTS;
        const uint kindA = MaterialsExtensionListKind(la, k);
        const int other = MaterialsExtensionListFind(lb, kindA);
        float otherStrength = 0.0f;
        [unroll]
        for (uint m = 0; m < MATERIALS_EXTENSION_SLOTS; ++m)
        {
            otherStrength = other == (int)m ? strengthB[m] : otherStrength;
        }
        kinds[k] = kindA;
        strengths[k] = inA ? (strengthA[min(k, MATERIALS_EXTENSION_SLOTS - 1u)] * wi + (other >= 0 ? otherStrength * wj : 0.0f)) / s : 0.0f;
        present[k] = inA;
        const bool inB = k < MaterialsExtensionListCount(lb) && k < MATERIALS_EXTENSION_SLOTS;
        const uint kindB = MaterialsExtensionListKind(lb, k);
        kinds[2u + k] = kindB;
        strengths[2u + k] = strengthB[min(k, MATERIALS_EXTENSION_SLOTS - 1u)] * wj / s;
        present[2u + k] = inB && MaterialsExtensionListFind(la, kindB) < 0;
    }
    // Past two, drop the lightest (among equals, the last) until two remain.
    [unroll]
    for (uint pass = 0; pass < 2u; ++pass)
    {
        uint alive = 0u;
        [unroll]
        for (uint k = 0; k < 4u; ++k)
        {
            alive += present[k] ? 1u : 0u;
        }
        int lightest = -1;
        [unroll]
        for (uint k = 0; k < 4u; ++k)
        {
            // Scanning backwards: the first strictly lighter from the end wins, so among equals the last. (HLSL evaluates both sides
            // of ||: the index is clamped, a local array read at -1 faults.)
            const uint at = 3u - k;
            lightest = present[at] && (lightest < 0 || strengths[at] < strengths[max(lightest, 0)]) ? (int)at : lightest;
        }
        [unroll]
        for (uint k = 0; k < 4u; ++k)
        {
            present[k] = present[k] && !(alive > 2u && (int)k == lightest);
        }
    }
    // The survivors in order into slots 0, 1.
    uint list = 0u;
    uint4 words[MATERIALS_EXTENSION_UNITS];
    float strength[MATERIALS_EXTENSION_SLOTS];
    [unroll]
    for (uint u = 0; u < MATERIALS_EXTENSION_UNITS; ++u)
    {
        words[u] = wordsA[u];
    }
    [unroll]
    for (uint m = 0; m < MATERIALS_EXTENSION_SLOTS; ++m)
    {
        strength[m] = strengthA[m];
    }
    [unroll]
    for (uint k = 0; k < 4u; ++k)
    {
        const uint slot = MaterialsExtensionListCount(list);
        const bool take = present[k] && slot < MATERIALS_EXTENSION_SLOTS;
        const uint from = k & 1u;
        [unroll]
        for (uint m = 0; m < MATERIALS_EXTENSION_SLOTS; ++m)
        {
            strength[m] = take && slot == m ? strengths[k] : strength[m];
            [unroll]
            for (uint u = 0; u < MATERIALS_EXTENSION_SLOT_UNITS; ++u)
            {
                const uint source = min(from, MATERIALS_EXTENSION_SLOTS - 1u) * MATERIALS_EXTENSION_SLOT_UNITS + u;
                words[m * MATERIALS_EXTENSION_SLOT_UNITS + u] =
                    take && slot == m ? (k < 2u ? wordsA[source] : wordsB[source]) : words[m * MATERIALS_EXTENSION_SLOT_UNITS + u];
            }
        }
        list = take ? MaterialsExtensionListAppend(list, kinds[k]) : list;
    }
    MaterialsClosureSetExtensionList(merged, list);
    f.extensionWords[i] = words;
    f.extensionStrength[i] = strength;
}
#endif

void MaterialsFitMerge(inout MaterialsForm f, int i, int j)
{
    const int top = MaterialsFormClusterTop(f, i);
    const float wi = f.weight[i];
    const float wj = f.weight[j];
    MaterialsClosure a = f.closures[i];
    MaterialsClosure b = f.closures[j];
    a.weight = wi;
    b.weight = wj;
    // Normals (SlabFit.h MergeNormals): one stays one; two take the weighted mean, the roughness widened by its shortening.
    float3 normal = a.normal;
    float widen = 0.0f;
    if (wi <= 0.0f)
    {
        normal = b.normal;
    }
    else if (wj > 0.0f && dot(a.normal, b.normal) < 1.0f - 1.0e-6f)
    {
        const float3 sum = a.normal * wi + b.normal * wj;
        const float length01 = length(sum) / (wi + wj);
        if (length01 <= 1.0e-9f)
        {
            widen = 1.0f;
        }
        else
        {
            normal = normalize(sum);
            widen = 2.0f * (1.0f - length01) / length01;
        }
    }
    MaterialsClosure merged = MaterialsFitMergeClosures(a, b, widen);
    merged.normal = normal;
#if MATERIALS_REGISTERED_EXTENSIONS
    MaterialsFitMergeExtensions(f, i, j, a, b, wi, wj, merged);
#else
    // Glints (SlabFit.h MergeExtensions): kept if either has one, the strength area-weighted.
    const bool ga = (a.flags & MATERIALS_CLOSURE_GLINT) != 0u;
    const bool gb = (b.flags & MATERIALS_CLOSURE_GLINT) != 0u;
    merged.flags = (merged.flags & ~MATERIALS_CLOSURE_GLINT) | (ga || gb ? MATERIALS_CLOSURE_GLINT : 0u);
    if ((ga || gb) && wi > 0.0f && wj > 0.0f)
    {
        f.extensionWords[i][0] = ga ? f.extensionWords[i][0] : f.extensionWords[j][0];
        f.extensionStrength[i][0] = ((ga ? f.extensionStrength[i][0] : 0.0f) * wi + (gb ? f.extensionStrength[j][0] : 0.0f) * wj) / (wi + wj);
    }
    else if (wi <= 0.0f)
    {
        f.extensionWords[i][0] = f.extensionWords[j][0];
        f.extensionStrength[i][0] = f.extensionStrength[j][0];
    }
#endif
    f.closures[i] = merged;
    MaterialsFormAddToAncestors(f, j, top, -wj);
    MaterialsFormAddToAncestors(f, i, top, wj);
    f.weight[i] += wj;
    MaterialsFormSplice(f, j);
}

// Layer(t, Layer(T, B)) -> Layer(Layer(t, T), B), the node ids keeping their roles.
void MaterialsFitRotate(inout MaterialsForm f, int l)
{
    const int l2 = f.child1[l];
    const int inner = f.child0[l2];
    const float w = f.weight[l];
    MaterialsFormReplace(f, l, l2);
    f.child0[l2] = l;
    f.parent[l] = l2;
    f.side[l] = 0u;
    f.child1[l] = inner;
    f.parent[inner] = l;
    f.side[inner] = 1u;
    f.weight[l2] = w;
    f.weight[l] = w;
}

void MaterialsFitFold(inout MaterialsForm f, int l)
{
    if (MaterialsFormIsLayer(f, f.child1[l]))
    {
        MaterialsFitRotate(f, l);
    }
    const int t = f.child0[l];
    const int x = f.child1[l];
    uint leaves;
    uint layers;
    MaterialsFormMembers(f, x, leaves, layers);
    const float w = f.weight[l];
    float present = 0.0f;
    [loop]
    for (uint k = 0; k < f.closureCount; ++k)
    {
        present += (leaves & (1u << k)) != 0u ? f.weight[k] : 0.0f;
    }
    const float presence = w > 0.0f ? MaterialsFitFraction(present, w) : 0.0f;
    const float share = 1.0f / (float)max(countbits(leaves), 1u);
    MaterialsClosure top = f.closures[t];
    top.weight = f.weight[t];
    const bool topGlint = (top.flags & MATERIALS_CLOSURE_GLINT) != 0u;
#if MATERIALS_REGISTERED_EXTENSIONS
    const uint topList = MaterialsClosureExtensionList(top);
    const uint4 topWords[MATERIALS_EXTENSION_UNITS] = f.extensionWords[t];
    const float topStrength[MATERIALS_EXTENSION_SLOTS] = f.extensionStrength[t];
#endif
    [loop]
    for (uint k = 0; k < f.closureCount; ++k)
    {
        if ((leaves & (1u << k)) == 0u)
        {
            continue;
        }
        MaterialsClosure base = f.closures[k];
        base.weight = f.weight[k];
        const bool baseGlint = (base.flags & MATERIALS_CLOSURE_GLINT) != 0u;
        MATERIALS_FIT_TRACE(2000.0f + (float)k);
        MATERIALS_FIT_TRACE(w);
        MATERIALS_FIT_TRACE(presence);
        MATERIALS_FIT_TRACE(share);
        MATERIALS_FIT_TRACE(top.weight);
        MATERIALS_FIT_TRACE(base.weight);
        MaterialsClosure folded = MaterialsFitFoldCover(top, base, w, presence, share);
        MATERIALS_FIT_TRACE(2100.0f + (float)k);
        MATERIALS_FIT_TRACE(folded.weight);
        MATERIALS_FIT_TRACE(folded.roughness);
        MATERIALS_FIT_TRACE(folded.diffuseRoughness);
        MATERIALS_FIT_TRACE3(folded.diffuseAlbedo);
        MATERIALS_FIT_TRACE3(folded.f0);
        folded.normal = base.normal;
#if MATERIALS_REGISTERED_EXTENSIONS
        // The base's extensions, then the top's kinds it lacks, up to two (SlabKindIds.h UnionExtensionKinds), each with its
        // own payload and strength.
        uint list = MaterialsClosureExtensionList(base);
        [unroll]
        for (uint e = 0; e < 2u; ++e)
        {
            const uint kind = MaterialsExtensionListKind(topList, e);
            const uint slot = MaterialsExtensionListCount(list);
            const bool add = e < MaterialsExtensionListCount(topList) && e < MATERIALS_EXTENSION_SLOTS && slot < MATERIALS_EXTENSION_SLOTS
                && MaterialsExtensionListFind(list, kind) < 0;
            [unroll]
            for (uint m = 0; m < MATERIALS_EXTENSION_SLOTS; ++m)
            {
                [flatten]
                if (add && slot == m)
                {
                    f.extensionStrength[k][m] = topStrength[min(e, MATERIALS_EXTENSION_SLOTS - 1u)];
                    [unroll]
                    for (uint u = 0; u < MATERIALS_EXTENSION_SLOT_UNITS; ++u)
                    {
                        f.extensionWords[k][m * MATERIALS_EXTENSION_SLOT_UNITS + u] =
                            topWords[min(e, MATERIALS_EXTENSION_SLOTS - 1u) * MATERIALS_EXTENSION_SLOT_UNITS + u];
                    }
                }
            }
            list = add ? MaterialsExtensionListAppend(list, kind) : list;
        }
        MaterialsClosureSetExtensionList(folded, list);
#else
        folded.flags = (folded.flags & ~MATERIALS_CLOSURE_GLINT) | (baseGlint || topGlint ? MATERIALS_CLOSURE_GLINT : 0u);
        if (!baseGlint && topGlint)
        {
            f.extensionWords[k][0] = f.extensionWords[t][0];
            f.extensionStrength[k][0] = f.extensionStrength[t][0];
        }
#endif
        const float added = folded.weight - f.weight[k];
        f.closures[k] = folded;
        if ((int)k != x)
        {
            MaterialsFormAddToAncestors(f, (int)k, x, added);
        }
        f.weight[k] += added;
    }
    MaterialsFormReplace(f, l, x);
    f.alive[l] = false;
    f.alive[t] = false;
}

void MaterialsFitSink(inout MaterialsForm f, int s, int l)
{
    const int top = MaterialsFormClusterTop(f, s);
    const float ws = f.weight[s];
    MaterialsFormAddToAncestors(f, s, top, -ws);
    MaterialsFormAddToAncestors(f, l, top, ws);
    MaterialsFormSplice(f, s);
    f.alive[s] = true;
    const int m = (int)min(f.nodeCount, (uint)MATERIALS_FORM_MAX_NODES - 1u);
    f.nodeCount = (uint)m + 1u;
    const int bottom = f.child1[l];
    f.kind[m] = (int)MATERIALS_SPLIT_MIX;
    f.alive[m] = true;
    f.parent[m] = l;
    f.side[m] = 1u;
    f.child0[m] = bottom;
    f.child1[m] = s;
    f.weight[m] = f.weight[bottom] + ws;
    f.parent[bottom] = m;
    f.side[bottom] = 0u;
    f.parent[s] = m;
    f.side[s] = 1u;
    f.child1[l] = m;
    f.weight[l] += ws;
}

void MaterialsFitApplyOp(inout MaterialsForm f, uint op)
{
    const uint kind = op & 0xffu;
    const int first = (int)((op >> 8) & 0xffu);
    const int second = (int)((op >> 16) & 0xffu);
    if (kind == MATERIALS_FIT_MERGE)
    {
        MaterialsFitMerge(f, first, second);
    }
    else if (kind == MATERIALS_FIT_FOLD)
    {
        MaterialsFitFold(f, first);
    }
    else if (kind == MATERIALS_FIT_SINK)
    {
        MaterialsFitSink(f, first, second);
    }
    else if (kind == MATERIALS_FIT_DROP_EXTENSION)
    {
        // The closure's extension at index second goes; a later one moves down (SlabFit.cpp DropExtension). A Distribution
        // extension is dropped (the smooth lobe); a Fresnel or Frame one is baked into the closure's F0, F90 and roughness first
        // (its kind's Bake, OP9.5b). An Interior extension is dropped as it is (OP10.4).
        MaterialsClosure c = f.closures[first];
        const uint list = MaterialsClosureExtensionList(c);
        const uint count = MaterialsExtensionListCount(list);
#if SLAB_REGISTERED_FRESNEL_EXTENSION_COUNT > 0 || SLAB_REGISTERED_FRAME_EXTENSION_COUNT > 0
        {
            const uint dropped = MaterialsExtensionListKind(list, second);
            [branch]
            if (second < count && SlabExtensionInterfaceShapesSpecular(SlabExtensionKindInterface(dropped)))
            {
                const uint unit = second * MATERIALS_EXTENSION_SLOT_UNITS;
                const uint4 words0 = f.extensionWords[first][unit];
#if MATERIALS_EXTENSION_SLOT_UNITS > 1
                const uint4 words1 = f.extensionWords[first][unit + 1u];
#else
                const uint4 words1 = uint4(0u, 0u, 0u, 0u);
#endif
                SlabSurfaceExtension e = SlabExtensionKindPayloadOf(dropped, words0, words1);
                e.kind = dropped;
                e.closure = 0u;
                e.strength = f.extensionStrength[first][second];
                SlabSurfaceClosure slab = SlabMakeSlabClosure(c.diffuseAlbedo, c.roughness, c.f0, c.diffuseRoughness, c.f90, c.normal, 1.0f,
                    SLAB_SURFACE_NO_COVER);
                slab = SlabExtensionKindBake(e, e.strength, slab);
                c.f0 = slab.p1.rgb;
                c.f90 = slab.p2.rgb;
                c.roughness = slab.p0.w;
            }
        }
#endif
        const bool shift = second == 0 && count > 1u;
        const uint kept = shift ? MaterialsExtensionListKind(list, 1u) : MaterialsExtensionListKind(list, 0u);
        MaterialsClosureSetExtensionList(c, count > 1u ? (kept << 2u) | 1u : 0u);
        f.closures[first] = c;
#if MATERIALS_REGISTERED_EXTENSIONS
        if (shift && MATERIALS_EXTENSION_SLOTS > 1u)
        {
            const uint last = MATERIALS_EXTENSION_SLOTS - 1u;
            f.extensionStrength[first][0] = f.extensionStrength[first][last];
            [unroll]
            for (uint u = 0; u < MATERIALS_EXTENSION_SLOT_UNITS; ++u)
            {
                f.extensionWords[first][u] = f.extensionWords[first][last * MATERIALS_EXTENSION_SLOT_UNITS + u];
            }
        }
#endif
    }
    else if (kind == MATERIALS_FIT_TO_SLAB)
    {
        MaterialsClosure c = f.closures[first];
        c.weight = f.weight[first];
        const float3 normal = c.normal;
        c = MaterialsFitToSlab(c);
        c.normal = normal;
        f.closures[first] = c;
    }
}

#endif // MATERIALS_SURFACE_FIT_HLSLI
