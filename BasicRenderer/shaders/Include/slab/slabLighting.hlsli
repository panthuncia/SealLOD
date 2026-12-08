#ifndef SLAB_LIGHTING_HLSLI
#define SLAB_LIGHTING_HLSLI

// Slab surfaces in BasicRenderer's lighting passes (docs/material/Slab_Implementation_Plan.md P4.1): the materials module's
// tables (MaterialsShaders/include/slabTableLoads.hlsli), a deferred pixel's slab surface rebuilt from storage (slabStorage.hlsli),
// and its image-based light. Lighting goes through the module's closure API (slabSurface.hlsli). This file is BasicRenderer's
// adapter from its FragmentInfo, MaterialInputs, surface targets and environment to the module's closures (it stays in the host
// until Materials_Module_Plan.md stages 4 and 7 move the surface loads and material inputs). Only passes that declare the
// Materials::Slab tables include it, through LIGHTING_SLAB_SURFACES (lighting.hlsli): DeferredShadingPass, SpecularIBLPass, the
// stochastic host surface and the path tracer. SLAB_LIGHTING_NO_STORAGE leaves out the deferred storage loader (for a pass
// without the surface targets: the path tracer builds its hits' surfaces with BuildSlabLightingSurface).
//
// Needs utilities.hlsli (FragmentInfo, the storage decode) and IBL.hlsli before it.

#include "MaterialsShaders/include/slabStorage.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/slabSurface.hlsli"

// A normal turned toward the view until n . v >= MIN_N_DOT_V, as GetFragmentInfoCanonicalSurface turns the shading normal.
float3 SlabLightingFaceView(float3 n, float3 v)
{
    return normalize(n + max(0.0f, -dot(n, v) + MIN_N_DOT_V) * v);
}

// A slab surface from its stored parts. Closure 0 is the V1 surface as the fragment carries it (GetFragmentInfoCanonicalSurface
// from the V1 targets, or FillFragmentInfoDirect for a slab material): diffuse albedo, RGB F0 and perceptual roughness, the
// view-facing shading normal, EON sigma from the OpenPBR row (not stored), F90 from F0. With a coat (T(1), coverage, F0,
// roughness, its normal turned to the view the same way) over closure 0, the coat is cover 0 and its own reflection is
// closure 1, weight C. With a fuzz layer (P5b.1: colour, weight, fuzz roughness) the fuzz is the outermost cover, over the
// coat when there is one (the coat's parent), and its sheen the last closure, weight w, on the top interface beneath it
// (the coat's normal, else the base's). The covers' interreflection is resolved (the whole pixel is the Layer). Emission is
// the fragment's, under every cover. SLAB_LIGHTING_SINGLE_CLOSURE (the deferred one-closure class) builds closure 0 only.
// F90 from F0, per channel (Schlick's model has no F90 of its own): 1 for every real interface, falling to 0 below F0 = 0.02, which no
// real material reaches (Schuler, "An Efficient and Physically Plausible Real-Time Shading Model", ShaderX7; Filament
// §4.4.4). An interface with F0 = 0 (IOR 1, glTF specularFactor 0, KHR_materials_unlit) then reflects nothing, also at
// grazing angles, where a fixed F90 = 1 made it a mirror.
float3 SlabF90FromF0(float3 f0)
{
    return saturate(50.0f * f0);
}

// extensionKind and extensionRecord (layout 6, P5b.5): closure 0's registered closure kind and its record, 0 for none; closure
// 0 is built as a Slab closure and turned into that kind (SlabExtensionClosureFromBase) before the covers above it resolve.
void BuildSlabLightingSurface(FragmentInfo f, bool hasCover, SlabStoredCover stored, bool hasFuzz, SlabStoredFuzz fuzz, uint extensionKind,
    uint4 extensionRecord, out SlabSurface s)
{
    s = (SlabSurface)0;
    s.emissionCover = SLAB_SURFACE_NO_COVER;
    s.closures[0] = SlabMakeSlabClosure(f.diffuseColor, f.perceptualRoughnessUnclamped, f.F0, f.baseDiffuseRoughness, SlabF90FromF0(f.F0), f.normalWS,
        1.0f, SLAB_SURFACE_NO_COVER);
    s.closureCount = 1u;
    s.emission = f.emissive;
#if !defined(SLAB_LIGHTING_SINGLE_CLOSURE)
#if SLAB_REGISTERED_CLOSURE_KIND_COUNT > 0
    if (extensionKind != 0u)
    {
        s.closures[0] = SlabExtensionClosureFromBase(extensionKind, s.closures[0], extensionRecord);
    }
#endif
    float3 topNormal = f.normalWS;
    if (hasCover)
    {
        const float3 coverNormal = SlabLightingFaceView(stored.normal, f.viewWS);
        const float3 coverF90 = SlabF90FromF0(stored.f0.xxx);
        s.covers[0] = SlabMakeDielectricCover(stored.transmittance, stored.roughness, stored.f0.xxx, coverF90, coverNormal, stored.coverage, 1.0f,
            f.coatDarkening);
        s.coverCount = 1u;
        s.closures[0].cover = 0;
        s.closures[1] = SlabMakeSlabClosure(0.0f.xxx, stored.roughness, stored.f0.xxx, 0.0f, coverF90, coverNormal, stored.coverage,
            SLAB_SURFACE_NO_COVER);
        s.closureCount = 2u;
        s.emissionCover = 0;
        topNormal = coverNormal;
    }
    if (hasFuzz)
    {
        const int fuzzCover = int(s.coverCount);
        s.covers[fuzzCover] = SlabMakeFuzzCover(fuzz.color, fuzz.roughness, topNormal, fuzz.weight, 1.0f, SLAB_SURFACE_NO_COVER);
        s.coverCount += 1u;
        if (hasCover)
        {
            s.covers[0].parent = fuzzCover; // the coat and its reflection lie under the fuzz
            s.closures[1].cover = fuzzCover;
        }
        else
        {
            s.closures[0].cover = fuzzCover;
            s.emissionCover = fuzzCover;
        }
        s.closures[s.closureCount] = SlabMakeFuzzClosure(fuzz.color, fuzz.roughness, topNormal, fuzz.weight, SLAB_SURFACE_NO_COVER);
        s.closureCount += 1u;
    }
    if (s.coverCount > 0u)
    {
        SlabSurfaceResolveCovers(s);
    }
#endif
}

// The coat on a pixel BuildSlabLightingSurface built: cover 0 when that is a Dielectric cover, else none.
bool SlabLightingHasCoat(SlabSurface s)
{
    return s.coverCount > 0u && s.covers[0].kind == SLAB_COVER_KIND_DIELECTRIC;
}

// The glint (P5b.2): the Glint distribution variant on closure 0's specular, the base's (BuildSlabLightingSurface).
void SlabLightingApplyGlint(inout SlabSurface s, SlabGlintContext g)
{
    s.variant = SlabMakeGlintVariant(g, 0u);
    s.variantCount = 1u;
}

// The fuzz layer as WriteCanonicalSurfaceSample stores it, from the material's inputs.
SlabStoredFuzz SlabLightingMaterialFuzz(MaterialInputs m)
{
    SlabStoredFuzz fuzz;
    fuzz.color = saturate(m.fuzzColor);
    fuzz.weight = saturate(m.fuzzWeight);
    fuzz.roughness = saturate(m.fuzzRoughness);
    return fuzz;
}

// A slab material's surface where nothing stored it (a ray's hit: the path tracer, ray traced reflections): the fragment
// FillFragmentInfoDirect filled for it (the slab base layer applied), the coat as the cover when it has coverage, and the
// fuzz layer when it has weight, as WriteCanonicalSurfaceSample (canonicalSurface.hlsl) stores them: T(1) = sqrt(coat_color),
// coverage coat_weight, F0 from coat_ior, the coat's roughness, the coat's normal (turned to the shading normal's side); the
// fuzz's colour, weight and roughness. Unquantized, where storage keeps halves and 10-bit fields.
void BuildSlabMaterialSurface(FragmentInfo f, MaterialInputs m, out SlabSurface s)
{
    SlabStoredCover cover = (SlabStoredCover)0;
    cover.transmittance = sqrt(saturate(m.coatColor));
    cover.coverage = m.coatWeight;
    cover.f0 = f.coatF0;
    cover.roughness = m.coatRoughness;
    cover.normal = dot(m.coatNormalWS, f.normalWS) < 0.0f ? -m.coatNormalWS : m.coatNormalWS;
    // A forward PSO compiled without a coat or a fuzz layer (CLOD_FORWARD_COAT, CLOD_FORWARD_FUZZ 0) builds none.
    // The coat and the fuzz are a Layer program's tops (MaterialDescriptionLowering), as material evaluation stores them
    // (MaterialWriteSurfaceSample): a material whose program evaluation writes as Single (a fallback-single mix) has neither,
    // here as in deferred.
    bool layered = true;
    if (m.openPBRMaterialDataIndex != 0xFFFFFFFFu)
    {
        const uint programTemplate = LoadSlabMaterialInfo(m.openPBRMaterialDataIndex).programTemplate;
        layered = programTemplate == SLAB_TEMPLATE_LAYER || programTemplate == SLAB_TEMPLATE_LAYER2;
    }
#if !defined(CLOD_FORWARD_COAT) || CLOD_FORWARD_COAT
    const bool hasCoat = layered && m.coatWeight > 0.0f;
#else
    const bool hasCoat = false;
#endif
#if !defined(CLOD_FORWARD_FUZZ) || CLOD_FORWARD_FUZZ
    const bool hasFuzz = layered && m.fuzzWeight > 0.0f;
#else
    const bool hasFuzz = false;
#endif
    // A registered closure kind (P5b.5) from the material's slab row, as evaluation stores it for deferred pixels.
    uint extensionKind = 0u;
    uint4 extensionRecord = 0u.xxxx;
#if SLAB_REGISTERED_CLOSURE_KIND_COUNT > 0
    if (m.openPBRMaterialDataIndex != 0xFFFFFFFFu)
    {
        const SlabMaterialInfo slabRow = LoadSlabMaterialInfo(m.openPBRMaterialDataIndex);
        extensionKind = slabRow.extensionKind;
        extensionRecord = uint4(slabRow.extensionRecord[0], slabRow.extensionRecord[1], slabRow.extensionRecord[2], slabRow.extensionRecord[3]);
    }
#endif
    BuildSlabLightingSurface(f, hasCoat, cover, hasFuzz, SlabLightingMaterialFuzz(m), extensionKind, extensionRecord, s);
#if !defined(CLOD_FORWARD_GLINT) || CLOD_FORWARD_GLINT
    // The glint (P5b.2) at the material's UV footprint: the fragment's gradients, or a ray cone's on a ray hit.
    if (m.glintEnabled != 0u)
    {
        SlabLightingApplyGlint(s, SlabGlintPrepare(SlabUnpackGlintParameters(m.glintParameters), m.glintUv, m.glintDUVdx, m.glintDUVdy));
    }
#endif
}

#if !defined(SLAB_LIGHTING_NO_STORAGE)
// Whether a contributor's domain BSDF owns the pixel (layout 5, P5b.3): generic lighting skips it, adding only the stored
// emission; the contributor lights it.
bool SlabLightingPixelIsDomain(uint2 pixel)
{
    Texture2D<uint> slabHeaderTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    return SlabHeaderIsDomain(SlabDecodeHeader(slabHeaderTexture[pixel]));
}

// A deferred pixel's slab surface (BuildSlabLightingSurface: the coat from the payloads when the header counts it, the fuzz
// from SlabFuzz and the glint from SlabGlint when their bits are set, closure 0's registered kind from SlabExt when the header
// names one), or false where the pixel holds no closure: a domain
// pixel, or a header-0 pixel (background; since P5b.3 every surface writer writes a header).
bool LoadSlabLightingSurface(FragmentInfo f, out SlabSurface s)
{
    s = (SlabSurface)0;
    const uint2 pixel = uint2(f.pixelCoords);
    Texture2D<uint> slabHeaderTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    const SlabStorageHeader header = SlabDecodeHeader(slabHeaderTexture[pixel]);
    if (header.layoutVersion != SLAB_STORAGE_LAYOUT_VERSION || header.closureCount == 0u)
    {
        return false;
    }
    SlabStoredCover stored = (SlabStoredCover)0;
    bool hasCover = false;
    SlabStoredFuzz fuzz = (SlabStoredFuzz)0;
#if !defined(SLAB_LIGHTING_SINGLE_CLOSURE)
    if (header.fuzz)
    {
        Texture2D<uint2> fuzzTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabFuzz)];
        fuzz = SlabDecodeFuzz(fuzzTexture[pixel]);
    }
    // The closures beyond the base: the fuzz's sheen, and the coat's reflection when the count has room for it.
    if (SlabHeaderHasCoat(header))
    {
        Texture2D<float4> normalRoughnessTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
        Texture2D<float4> payload0Texture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Payload0)];
        Texture2D<float4> payload1Texture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Payload1)];
        stored = SlabDecodeCover(normalRoughnessTexture[pixel], payload0Texture[pixel], payload1Texture[pixel]);
        hasCover = true;
    }
#endif
    uint4 extensionRecord = 0u.xxxx;
#if !defined(SLAB_LIGHTING_SINGLE_CLOSURE) && SLAB_REGISTERED_CLOSURE_KIND_COUNT > 0
    if (header.extensionKind != 0u)
    {
        Texture2D<uint4> extTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabExt)];
        extensionRecord = extTexture[pixel];
    }
#endif
    BuildSlabLightingSurface(f, hasCover, stored, header.fuzz, fuzz, header.extensionKind, extensionRecord, s);
#if !defined(SLAB_LIGHTING_SINGLE_CLOSURE)
    if (header.glint)
    {
        Texture2D<uint4> glintTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabGlint)];
        SlabLightingApplyGlint(s, SlabDecodeGlint(glintTexture[pixel]));
    }
#endif
    return true;
}
#endif

// Whether any closure faces both the light and the view: otherwise the light's contribution is exactly zero.
bool SlabLightingFacesLight(SlabSurface s, float3 l, float3 v)
{
    bool faces = false;
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        if (i < s.closureCount)
        {
            faces = faces || (dot(s.closures[i].normal, l) > 0.0f && dot(s.closures[i].normal, v) > 0.0f);
        }
    }
    return faces;
}

// The closure whose interface V1 NormalRoughness holds (layout 2, D6), the one reflection tracing serves: the coat's
// reflection (closure 1, BuildSlabLightingSurface) on a coated pixel, else closure 0. The fuzz is no interface: it keeps
// the one beneath it.
uint SlabLightingTracedClosure(SlabSurface s)
{
    return SlabLightingHasCoat(s) ? 1u : 0u;
}

struct SlabLightingResponse
{
    float3 diffuse;
    float3 specular;
};

// Image-based light, per closure, by the split sum (Karis 2013): the environment's radiance over each lobe times the lobe's
// directional albedo (SlabClosureKindAlbedo, cover transfer included through SlabSurfaceAlbedoThroughput, the same
// closed form as SlabSurfaceDirectionalAlbedo). The split sum treats the radiance as constant over the lobe; the cover's
// transfer is averaged over the lobe's directions rather than taken at its reflection direction, so a constant
// environment returns exactly the albedo. Diffuse: the order-2 SH irradiance at the closure's normal (closure 0 bends it
// toward the screen-space bent normal, as the legacy path does) over pi. Specular: the prefiltered environment at the
// closure's dominant direction and roughness; the traced closure takes the screen-space or ray traced reflection sample
// instead when the caller has one. The sample was traced for V1 NormalRoughness, the top visible interface (D6): the
// cover's reflection, closure 1, on a covered pixel, else closure 0 (SlabLightingTracedClosure). AO as the legacy path applies it:
// the diffuse AO with Jimenez's multi-bounce on the diffuse, Lagarde's specular occlusion with multi-bounce on F0.
// The sheen lobe (the Fuzz kind) is no GGX lobe: it leans toward the horizon and back toward the light, so no single lookup
// of the GGX-prefiltered environment stands for it (BF-28). It is filtered importance sampled (Krivanek and Colbert 2008):
// SLAB_SHEEN_IBL_TAPS fixed, stratified directions from the lobe's own sampler, each looked up at the prefilter roughness
// whose footprint matches the solid angle the tap stands for, 1 / (taps * pdf). The lobe integrates to the albedo, which the
// caller applies, so the mean of the taps is the radiance it averages. SlabSurfaceTests mirrors it (TestIblSplitSum).
#define SLAB_SHEEN_IBL_TAPS 8u

float3 SlabSheenPrefilteredRadiance(SlabSurfaceClosure closure, float3 v, uint prefilteredCubemapDescriptorIndex)
{
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 vl = SlabToLocal(frame, v);
    float3 radiance = 0.0f.xxx;
    [unroll]
    for (uint k = 0; k < SLAB_SHEEN_IBL_TAPS; ++k)
    {
        const float2 u = float2((float(k) + 0.5f) / float(SLAB_SHEEN_IBL_TAPS), frac(0.5f + float(k) * 0.6180339887f));
        const float3 l = SlabClosureKindSampleLocal(closure, vl, u, SLAB_LOBE_SPECULAR);
        const float pdf = SlabClosureKindPdfLocal(closure, l, vl, SLAB_LOBE_SPECULAR);
        const float solidAngle = 1.0f / (float(SLAB_SHEEN_IBL_TAPS) * max(pdf, 1.0e-6f));
        const float alpha = clamp(sqrt(solidAngle / PI), 0.05f, 1.0f);
        radiance += prefilteredRadiance(SlabToWorld(frame, l), sqrt(alpha), prefilteredCubemapDescriptorIndex);
    }
    return radiance / float(SLAB_SHEEN_IBL_TAPS);
}

SlabLightingResponse EvaluateSlabIBL(SlabSurface s, float3 v, float3 bentNormal, float diffuseAO, uint environmentIndex, bool diffuse,
    bool specular, bool hasTracedSample, float3 tracedSample)
{
    SlabLightingResponse result;
    result.diffuse = 0.0f.xxx;
    result.specular = 0.0f.xxx;
    StructuredBuffer<EnvironmentInfo> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::InfoBuffer)];
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        if (i >= s.closureCount)
        {
            break;
        }
        const SlabSurfaceClosure closure = s.closures[i];
        const float muV = dot(closure.normal, v);
        if (muV <= 0.0f)
        {
            continue;
        }
        const SlabSurfaceResponse albedo = SlabClosureKindAlbedo(closure, muV);
        const SlabSurfaceResponse through = SlabSurfaceAlbedoThroughput(s, closure, v);
        const SlabClosureShape shape = SlabClosureKindShape(closure);
        if (diffuse && SlabClosureKindLobeEligible(closure, SLAB_LOBE_DIFFUSE))
        {
            const float3 irradianceNormal = i == 0u ? normalize(closure.normal + bentNormal) : closure.normal;
            float3 scattered = max(irradianceSH(irradianceNormal, environmentIndex), 0.0f) * Fd_Lambert() * albedo.diffuse * through.diffuse * diffuseAO;
            multiBounceAO(diffuseAO, shape.diffuseColor, scattered);
            result.diffuse += scattered;
        }
        if (specular)
        {
            const float perceptualRoughness = shape.roughness;
            const float alpha = perceptualRoughness * perceptualRoughness;
            float3 radiance;
            if (hasTracedSample && i == SlabLightingTracedClosure(s))
            {
                radiance = tracedSample;
            }
            else if (closure.kind == SLAB_CLOSURE_KIND_FUZZ)
            {
                radiance = SlabSheenPrefilteredRadiance(closure, v, environments[environmentIndex].prefilteredCubemapDescriptorIndex);
            }
            else
            {
                const float3 r = getReflectedVector(reflect(-v, closure.normal), closure.normal, alpha);
                radiance = prefilteredRadiance(r, perceptualRoughness, environments[environmentIndex].prefilteredCubemapDescriptorIndex);
            }
            float3 reflected = radiance * albedo.specular * through.specular;
            multiBounceSpecularAO(computeSpecularAO(muV, diffuseAO, alpha), shape.specularColor, reflected);
            result.specular += reflected;
        }
    }
    return result;
}

#endif // SLAB_LIGHTING_HLSLI
