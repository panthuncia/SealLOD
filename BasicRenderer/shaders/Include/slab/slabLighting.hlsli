#ifndef SLAB_LIGHTING_HLSLI
#define SLAB_LIGHTING_HLSLI

// Slab closures in BasicRenderer's lighting passes (docs/material/Slab_Implementation_Plan.md P4.1): the materials module's
// tables (MaterialsShaders/include/slabTableLoads.hlsli) and closure API (slabSurface.hlsli), and the pieces of BasicRenderer's
// adapter that the surfaces it lights share. Only passes that declare the Materials::Slab tables include it, through
// LIGHTING_SLAB_SURFACES (lighting.hlsli). Every surface the light loop takes is a FormSurface (formSurface.hlsli,
// LIGHTING_FORM_SURFACES): a stored pixel, a program's fitted tree or terrain's tree in registers. The SlabSurface built from a
// material's inputs where nothing stored it, and its lighting, are gone (stage 14c).
//
// Needs utilities.hlsli (FragmentInfo, the storage decode) and IBL.hlsli before it.

#include "MaterialsShaders/include/slabStorage.hlsli"
#define SLAB_TABLE_SAMPLER g_linearClamp
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/slabSurface.hlsli"

// A normal turned toward the view until n . v >= MIN_N_DOT_V, as GetFragmentInfoCanonicalSurface turns the shading normal.
float3 SlabLightingFaceView(float3 n, float3 v)
{
    return normalize(n + max(0.0f, -dot(n, v) + MIN_N_DOT_V) * v);
}

// F90 from F0, per channel (Schlick's model has no F90 of its own): 1 for every real interface, falling to 0 below F0 = 0.02, which no
// real material reaches (Schuler, "An Efficient and Physically Plausible Real-Time Shading Model", ShaderX7; Filament
// §4.4.4). An interface with F0 = 0 (IOR 1, glTF specularFactor 0, KHR_materials_unlit) then reflects nothing, also at
// grazing angles, where a fixed F90 = 1 made it a mirror.
float3 SlabF90FromF0(float3 f0)
{
    return saturate(50.0f * f0);
}

struct SlabLightingResponse
{
    float3 diffuse;
    float3 specular;
};

// The sheen lobe (the Fuzz kind) is no GGX lobe: it leans toward the horizon and back toward the light, so no single lookup
// of the GGX-prefiltered environment stands for it (BF-28). Its image-based light (formSurface.hlsli's split sum) is filtered
// importance sampled (Krivanek and Colbert 2008): SLAB_SHEEN_IBL_TAPS fixed, stratified directions from the lobe's own sampler,
// each looked up at the prefilter roughness whose footprint matches the solid angle the tap stands for, 1 / (taps * pdf). The
// lobe integrates to the albedo, which the caller applies, so the mean of the taps is the radiance it averages.
// SlabSurfaceTests mirrors it (TestIblSplitSum).
#define SLAB_SHEEN_IBL_TAPS 8u

float3 SlabSheenPrefilteredRadiance(SlabSurfaceClosure closure, float3 v, uint prefilteredCubemapDescriptorIndex)
{
    // The lobe maps a cosine direction o to p = M o, and its density along p is o's times aInv^2 |p|^3 (SlabFuzzLtcDensity at p / |p|).
    // So a tap needs no unit direction and no second map: SampleLocal and PdfLocal of the Fuzz kind in closed form.
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 vl = SlabToLocal(frame, v);
    const float4 ltc = SlabLookupFuzz(saturate(closure.p0.w), max(vl.z, 0.0f));
    const bool cosine = ltc.x <= SLAB_FUZZ_MIN_AINV;
    const float a = cosine ? 1.0f : ltc.x;
    const float b = cosine ? 0.0f : ltc.y;
    const float2 cs = cosine ? float2(1.0f, 0.0f) : SlabFuzzViewAzimuth(vl);
    const float3 along = (frame.t * cs.x + frame.b * cs.y) / a;
    const float3 across = (frame.b * cs.x - frame.t * cs.y) / a;
    TextureCube<float4> environment = ResourceDescriptorHeap[prefilteredCubemapDescriptorIndex];
    uint width;
    uint height;
    uint mips;
    environment.GetDimensions(0u, width, height, mips); // roughness 0 to 1 over the mip chain (prefilteredRadiance)
    float3 radiance = 0.0f.xxx;
    [unroll]
    for (uint k = 0; k < SLAB_SHEEN_IBL_TAPS; ++k)
    {
        const float3 o = SlabSampleCosine(float2((float(k) + 0.5f) / float(SLAB_SHEEN_IBL_TAPS), frac(0.5f + float(k) * 0.6180339887f)));
        const float3 p = along * (o.x - b * o.z) + across * o.y + frame.n * o.z;
        const float length2 = dot(p, p);
        // sqrt(solid angle / pi), the solid angle 1 / (taps * pdf), clamped; the lookup's roughness is its root.
        const float alpha2 = 1.0f / max(float(SLAB_SHEEN_IBL_TAPS) * o.z * a * a * length2 * sqrt(length2), 1.0e-6f);
        const float roughness = sqrt(sqrt(clamp(alpha2, 0.05f * 0.05f, 1.0f)));
        radiance += environment.SampleLevel(g_linearClamp, p, roughness * float(mips - 1u)).rgb;
    }
    return radiance / float(SLAB_SHEEN_IBL_TAPS);
}

#endif // SLAB_LIGHTING_HLSLI
