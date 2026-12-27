#ifndef FORM_SURFACE_HLSLI
#define FORM_SURFACE_HLSLI

// A stored pixel of storage layout 7 as the lighting passes light it (docs/material/Materials_Renderer_Storage.md;
// docs/material/Materials_Storage_Layout.md). The header picks the pixel's lighting class (surfaceHeader.hlsli):
//   - simple: one Slab closure from the guide targets, as the fragment holds them (GetFragmentInfoCanonicalSurface). Lit by
//     the closure alone (MaterialsLightingSimple), exactly as layout 6 lit a one-closure slab.
//   - small, general: the record decoded into its canonical tree (MaterialsDecodeTree), every closure's normal turned toward
//     the view as the fragment's is, and lit through the module's generic surface lighting (MaterialsLightingPrepare once,
//     MaterialsLightingEvaluate per light: surfaceLighting.hlsli). Every local array is indexed by a constant or a select.
// Emission is the stored root emission, folded at the view when it was written (normal form N8): no cover attenuates it here.
//
// FORM_SURFACE_CLASS compiles one class (a permutation per class, plan §6.3): 2 simple only, 3 small (the tree sized for 2
// closures), 4 general. Undefined, the surface takes any pixel: a runtime branch between the simple closure and the general
// form (the stochastic host, specular IBL and the unclassified deferred dispatches).
//
// FORM_SURFACE_EXTENSIONS 0 leaves out the closure extensions' decode and lighting (D176): for a permutation that is only given
// pixels whose header has no extension (MaterialsHeaderHasExtensions).
//
// The light loop's interface (lighting.hlsli): LightingSurfaceFacesLight, LightingSurfaceEvaluate, LightingSurfaceIBL,
// LightingSurfaceEmission. Image-based light is the split sum per closure (FormSurfaceClosureIBL): each closure's directional
// albedo times its transfer, the generic lighting's terms with every present cover's transmission taken at the lobe's
// dominant direction (the reflection for the specular lobe, the closure's normal for the diffuse one). A closure's Fresnel and
// Frame extensions are baked into it first (MaterialsLightingImageClosure, OP9.5d); the prefiltered environment is HDR.
//
// Needs slabLighting.hlsli (the tables, SlabLightingFaceView, SlabSheenPrefilteredRadiance) and IBL.hlsli before it. The pass
// declares the surface (org::materials::DeclareClosureLighting: the header, the record offset and the pool).

#include "MaterialsShaders/include/surfaceHeader.hlsli"

// 1 in a pass that lights surfaces other than the camera's pixels (a reflection's hits): the ray traced subsurface pass adds the light
// that enters the medium to the camera's pixels alone, so such a surface keeps its local fallback while that pass runs.
#ifndef FORM_SURFACE_SUBSURFACE_LOCAL
#define FORM_SURFACE_SUBSURFACE_LOCAL 0
#endif

#ifndef FORM_SURFACE_EXTENSIONS
#define FORM_SURFACE_EXTENSIONS 1
#endif
#if !FORM_SURFACE_EXTENSIONS
#define MATERIALS_RECORD_EXTENSIONS 0
#define MATERIALS_LIGHTING_EXTENSION_KINDS 0u
#endif

#if defined(FORM_SURFACE_CLASS) && FORM_SURFACE_CLASS == 2
#define FORM_SURFACE_COMPLEX 0
#else
#define FORM_SURFACE_COMPLEX 1
#if defined(FORM_SURFACE_CLASS) && FORM_SURFACE_CLASS == 3 && !defined(MATERIALS_FORM_MAX_CLOSURES)
#define MATERIALS_FORM_MAX_CLOSURES 2
#endif
// The general class and the any-class surface hold 3 closures (base, coat, fuzz: what the deleted transitional writer stored;
// stage 14d). Sizing them for the format's 4 doubles the term slots (15 against 7) and costs the
// general class more (Materials_Renderer_Storage.md §5). A pixel with more closures than the surface holds is lit by its
// simple projection (FormSurfaceLoad). Compiled programs (stage 3) lift this with a 4-closure permutation.
#if !defined(MATERIALS_FORM_MAX_CLOSURES)
#define MATERIALS_FORM_MAX_CLOSURES 3
#endif
#endif

// Every class reads the pool: a complex pixel's record, and layout 11's simple SUBSURFACE pixel's one unit (OP10.8).
uint FormSurfacePoolLoad(uint address)
{
    StructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::RecordPool)];
    return pool[address];
}
#define MATERIALS_RECORD_POOL_LOAD(address) FormSurfacePoolLoad(address)
#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"
#if FORM_SURFACE_COMPLEX
#define FORM_SURFACE_MAX_CLOSURES MATERIALS_LIGHTING_MAX_CLOSURES
#else
#define FORM_SURFACE_MAX_CLOSURES 1
#endif

#if FORM_SURFACE_EXTENSIONS && MATERIALS_REGISTERED_EXTENSIONS && SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
// OP10.8: a SUBSURFACE pixel of any class (layout 11's simple ones in every permutation).
#define FORM_SURFACE_SUBSURFACE_ANY 1
#include "MaterialsShaders/include/slabExtensionSubsurface.hlsli"

// The SUBSURFACE (INTERIOR) words' medium (slabExtensionInterior.hlsli's coefficients).
void FormSurfaceDecodeSubsurface(uint4 words, out float3 sigmaA, out float3 sigmaS, out float g)
{
    sigmaA = float3(SlabInteriorDecodeCoefficient(words.y), SlabInteriorDecodeCoefficient(words.y >> 16), SlabInteriorDecodeCoefficient(words.z));
    sigmaS = float3(SlabInteriorDecodeCoefficient(words.z >> 16), SlabInteriorDecodeCoefficient(words.w), SlabInteriorDecodeCoefficient(words.w >> 16));
    g = (float((words.x >> 1) & 0xffffu) - 32767.0f) / 32767.0f;
}

// The multiple-scattering albedo A of a SUBSURFACE's words (the local fallback's colour).
float3 FormSurfaceSubsurfaceAlbedo(uint4 words)
{
    float3 sigmaA, sigmaS;
    float g;
    FormSurfaceDecodeSubsurface(words, sigmaA, sigmaS, g);
    return SlabSubsurfaceMultipleScatteringAlbedo(sigmaS / max(sigmaA + sigmaS, 1.0e-20f), g);
}

// A simple SUBSURFACE pixel's words (layout 11: its record's one unit) and their weight, the slot's strength included.
uint4 FormSurfaceSimpleSubsurfaceWords(uint2 pixel, out float weight)
{
    Texture2D<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::RecordOffset)];
    const uint4 words = MaterialsSimpleSubsurfaceWords(offsets[pixel]);
    weight = float((words.x >> 17) & 0x1ffu) * (1.0f / 511.0f) * MaterialsFromUnorm(words.x >> 26, 6u);
    return words;
}
#else
#define FORM_SURFACE_SUBSURFACE_ANY 0
#endif

#if FORM_SURFACE_COMPLEX && FORM_SURFACE_SUBSURFACE_ANY
#define FORM_SURFACE_SUBSURFACE 1
// The surface's first Slab closure with a SUBSURFACE extension (OP10.6/OP10.7): its index, the extension's words and its weight
// (times the slot's strength). False for none. The id is tested rather than SLAB_EXTENSION_KIND_SUBSURFACE (D152).
bool FormSurfaceFindSubsurface(MaterialsLightingSurface s, out uint closure, out uint4 words, out float weight)
{
    closure = 0u;
    words = 0u.xxxx;
    weight = 0.0f;
    [unroll]
    for (uint c = 0u; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c) {
        const uint list = s.extensionList[c];
        [unroll]
        for (uint k = 0u; k < MATERIALS_EXTENSION_SLOTS; ++k) {
            if (weight == 0.0f && s.closures[c].weight > 0.0f && s.closures[c].kind == SLAB_CLOSURE_KIND_SLAB && k < MaterialsExtensionListCount(list)
                && MaterialsExtensionListKind(list, k) == MATERIALS_SUBSURFACE_EXTENSION_ID) {
                closure = c;
                words = s.extensionWords[c][k * MATERIALS_EXTENSION_SLOT_UNITS];
                weight = float((words.x >> 17) & 0x1ffu) * (1.0f / 511.0f) * saturate(s.extensionStrength[c][k]);
            }
        }
    }
    return weight > 0.0f;
}

// OP10.7: while the ray traced subsurface pass runs (PerFrameBuffer.subsurfaceRayTraced, RayTracedSubsurfacePass.h), the local
// fallback's share leaves the diffuse: closure c's albedo loses w A (as the path tracer's PathTraceSubsurfaceFold takes it), and
// the pass adds what enters the medium after lighting.
void FormSurfaceFoldSubsurface(inout MaterialsLightingSurface lit)
{
    uint closure;
    uint4 words;
    float weight;
    if (!FormSurfaceFindSubsurface(lit, closure, words, weight)) {
        return;
    }
    float3 sigmaA, sigmaS;
    float g;
    FormSurfaceDecodeSubsurface(words, sigmaA, sigmaS, g);
    const float3 A = SlabSubsurfaceMultipleScatteringAlbedo(sigmaS / max(sigmaA + sigmaS, 1.0e-20f), g);
    [unroll]
    for (uint i = 0u; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i) {
        if (i == closure) {
            lit.closures[i].p0.rgb = max(lit.closures[i].p0.rgb - weight * A, 0.0f.xxx);
        }
    }
}
#else
#define FORM_SURFACE_SUBSURFACE 0
#endif

struct FormSurface
{
    uint lightingClass;             // MATERIALS_LIGHTING_*: simple, small or general once loaded
#if FORM_SURFACE_COMPLEX
    MaterialsLightingSurface lit;   // the complex classes' prepared tree; a simple pixel's closure is its slot 0
    uint baseMask;                  // closures in no top: their diffuse irradiance bends toward the bent normal
    uint traced;                    // the closure the traced reflection sample stands for
#else
    SlabSurfaceClosure simple;      // the simple class's closure (FormSurfaceSimple)
#endif
    float3 emission;
};

// The simple class's closure. A pixel is simple or complex, never both, so where a permutation takes both they share storage: a
// field of its own kept 17 more values in registers through every pass. (With MATERIALS_LIGHTING_PACKED_CLOSURES it is quantized as a
// record's; those permutations get a simple pixel only as the projection of one with too many closures.)
SlabSurfaceClosure FormSurfaceSimple(FormSurface s)
{
#if FORM_SURFACE_COMPLEX
    return MaterialsLightingUnpack(s.lit.closures[0]);
#else
    return s.simple;
#endif
}
void FormSurfaceSetSimple(inout FormSurface s, SlabSurfaceClosure closure)
{
#if FORM_SURFACE_COMPLEX
    s.lit.closures[0] = MaterialsLightingPack(closure);
    // A tree of one closure, for the permutations that light every pixel as one (FormSurfaceIsComplex).
    s.lit.termBare[0] = 1.0f;
#if SLAB_SURFACE_TRANSMISSION
    s.lit.viewThrough[0] = 1.0f.xxx;
#endif
    s.baseMask = 1u;
    s.traced = 0u;
#else
    s.simple = closure;
#endif
}

uint FormSurfaceHeader(uint2 pixel)
{
    Texture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    return headers[pixel];
}

// Whether the surface is lit as a tree. With MATERIALS_LIGHTING_PACKED_CLOSURES always: a simple closure is rare there, and a second
// evaluator for it holds its decoded closure through the light loop.
bool FormSurfaceIsComplex(FormSurface s)
{
#if FORM_SURFACE_COMPLEX && MATERIALS_LIGHTING_PACKED_CLOSURES
    return true;
#elif FORM_SURFACE_COMPLEX
    return s.lightingClass > MATERIALS_LIGHTING_SIMPLE;
#else
    return false;
#endif
}

#if FORM_SURFACE_COMPLEX
// A complex surface from a tree in registers, v the view direction (world, unit, toward the viewer): a stored pixel's decoded
// tree, or a program's fitted tree in a forward pass (stage 6). Every closure's normal is turned toward the view, as the
// fragment's (and layout 6's cover normal) is. The emission is the tree's.
FormSurface FormSurfaceFromTree(MaterialsTree tree, float3 v)
{
    FormSurface s = (FormSurface)0;
    s.lightingClass = MATERIALS_LIGHTING_GENERAL;
    s.emission = tree.emission;
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        tree.closures[i].normal = SlabLightingFaceView(tree.closures[i].normal, v);
        s.baseMask |= i < tree.count && tree.closures[i].crossing < 0.0f && tree.closures[i].kind != 1u ? 1u << i : 0u;
    }
    // The reflection sample was traced for the closure NormalRoughness holds (D6).
    s.traced = (uint)max(MaterialsTreeGuideClosure(tree), 0);
    s.lit = MaterialsLightingPrepare(tree, v);
    return s;
}
#endif

// The pixel's surface from its header and the fragment GetFragmentInfoCanonicalSurface read; false for a background or
// domain pixel (no closure to light).
bool FormSurfaceLoad(FragmentInfo f, uint header, out FormSurface s)
{
    s = (FormSurface)0;
    s.lightingClass = MaterialsClassifyHeader(header);
    s.emission = f.emissive;
    if (s.lightingClass < MATERIALS_LIGHTING_SIMPLE)
    {
        return false;
    }
#if FORM_SURFACE_COMPLEX
    [branch]
    if (s.lightingClass > MATERIALS_LIGHTING_SIMPLE && MaterialsHeaderClosures(header) <= MATERIALS_TREE_CLOSURES)
    {
        const uint2 pixel = uint2(f.pixelCoords);
        Texture2D<float4> baseColorOpacity = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity)];
        Texture2D<float4> normalRoughness = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
        Texture2D<float4> specularAo = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SpecularAo)];
        Texture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Emissive)];
        Texture2D<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::RecordOffset)];
        const MaterialsTree tree = MaterialsDecodeTree(header, baseColorOpacity[pixel], normalRoughness[pixel], specularAo[pixel],
            emissive[pixel], offsets[pixel]);
        const uint lightingClass = s.lightingClass;
        const float3 emission = s.emission;
        s = FormSurfaceFromTree(tree, f.viewWS);
        s.lightingClass = lightingClass;
        s.emission = emission;
#if FORM_SURFACE_SUBSURFACE && !FORM_SURFACE_SUBSURFACE_LOCAL
        [branch]
        if ((header & MATERIALS_HEADER_SUBSURFACE) != 0u) {
            ConstantBuffer<PerFrameBuffer> subsurfaceFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
            if (subsurfaceFrame.subsurfaceRayTraced != 0u) {
                FormSurfaceFoldSubsurface(s.lit);
            }
        }
#endif
        return true;
    }
    s.lightingClass = MATERIALS_LIGHTING_SIMPLE;
#endif
    float3 diffuse = f.diffuseColor;
#if FORM_SURFACE_SUBSURFACE_ANY && !FORM_SURFACE_SUBSURFACE_LOCAL
    // Layout 11 (OP10.8, D149): a simple SUBSURFACE pixel. While the ray traced subsurface pass runs, its local fallback's share
    // leaves the diffuse (as FormSurfaceFoldSubsurface takes it from a complex pixel's closure).
    [branch]
    if ((header & (MATERIALS_HEADER_SIMPLE | MATERIALS_HEADER_SUBSURFACE)) == (MATERIALS_HEADER_SIMPLE | MATERIALS_HEADER_SUBSURFACE))
    {
        ConstantBuffer<PerFrameBuffer> subsurfaceFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        if (subsurfaceFrame.subsurfaceRayTraced != 0u)
        {
            float weight;
            const uint4 words = FormSurfaceSimpleSubsurfaceWords(uint2(f.pixelCoords), weight);
            diffuse = max(diffuse - weight * FormSurfaceSubsurfaceAlbedo(words), 0.0f.xxx);
        }
    }
#endif
    FormSurfaceSetSimple(s, SlabMakeSlabClosure(diffuse, f.perceptualRoughnessUnclamped, f.F0, f.baseDiffuseRoughness, SlabF90FromF0(f.F0), f.normalWS,
        1.0f, SLAB_SURFACE_NO_COVER));
    return true;
}

#if FORM_SURFACE_SUBSURFACE_ANY
// What light leaving the medium of closure `index` (FormSurfaceSubsurfaceOf) keeps: the closure's area weight and its covers'
// attenuation of its diffuse light (MaterialsLightingSubsurfaceThrough), as the path tracer's walk entry. 1 for a simple pixel: weight
// 1, no cover.
float3 FormSurfaceSubsurfaceTransfer(FormSurface s, uint index)
{
#if FORM_SURFACE_SUBSURFACE
    return MaterialsLightingSubsurfaceThrough(s.lit, index) * MaterialsLightingClosureAt(s.lit, index).weight;
#else
    return 1.0f.xxx;
#endif
}

// A pass that builds its own fragment (only pixelCoords and viewWS) before FormSurfaceLoad: a simple pixel's closure fields from
// the guide targets, as GetFragmentInfoCanonicalSurface reads them.
void FormSurfaceSimpleFragment(inout FragmentInfo f)
{
    const uint2 pixel = uint2(f.pixelCoords);
    Texture2D<float4> baseColorOpacity = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity)];
    Texture2D<float4> normalRoughness = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
    Texture2D<float4> specularAo = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SpecularAo)];
    Texture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Emissive)];
    const float4 nr = normalRoughness[pixel];
    const float3 sq = specularAo[pixel].rgb;
    f.diffuseColor = baseColorOpacity[pixel].rgb;
    f.F0 = sq * sq;
    f.perceptualRoughnessUnclamped = nr.w;
    f.baseDiffuseRoughness = saturate(emissive[pixel].a);
    f.normalWS = normalize(nr.xyz);
    const float nv = dot(f.normalWS, f.viewWS);
    f.normalWS = normalize(f.normalWS + max(0.0f, -nv + MIN_N_DOT_V) * f.viewWS);
}

// OP10.7/OP10.8: the SUBSURFACE a loaded pixel carries (header bit 25): the closure it is on (the entry's specular and normal),
// its index in the surface, its words and its weight on that closure (the slot's strength included, the closure's own area weight and
// its covers not). A simple pixel's (layout 11) from the guide targets and its record's one unit; a complex pixel's from its tree
// (FormSurfaceFindSubsurface; a permutation without one finds none). False for none.
bool FormSurfaceSubsurfaceOf(FormSurface s, uint header, uint2 pixel, out SlabSurfaceClosure closure, out uint index, out uint4 words, out float weight)
{
    closure = FormSurfaceSimple(s);
    index = 0u;
    words = 0u.xxxx;
    weight = 0.0f;
    if ((header & MATERIALS_HEADER_SUBSURFACE) == 0u)
    {
        return false;
    }
    if ((header & MATERIALS_HEADER_SIMPLE) != 0u)
    {
        words = FormSurfaceSimpleSubsurfaceWords(pixel, weight);
        return weight > 0.0f;
    }
#if FORM_SURFACE_SUBSURFACE
    if (s.lightingClass > MATERIALS_LIGHTING_SIMPLE)
    {
        if (!FormSurfaceFindSubsurface(s.lit, index, words, weight))
        {
            return false;
        }
        closure = s.lit.closures[0];
        [unroll]
        for (uint i = 1u; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
        {
            if (i == index)
            {
                closure = s.lit.closures[i];
            }
        }
        return true;
    }
#endif
    return false;
}
#endif

// Every closure and cover on one normal (the stochastic guide's geometric-normal sum). A complex pixel's prepared terms keep
// their view-side values: an approximation the guide's importance tolerates.
FormSurface FormSurfaceWithNormal(FormSurface s, float3 normal)
{
    FormSurface result = s;
#if FORM_SURFACE_COMPLEX
    [unroll]
    for (uint c = 0; c < FORM_SURFACE_MAX_CLOSURES; ++c)
    {
        MaterialsLightingStoreNormal(result.lit.closures[c], normal);
#if !MATERIALS_LIGHTING_PACKED_CLOSURES
        result.lit.covers[c].normal = normal;
#endif
    }
#else
    result.simple.normal = normal;
#endif
    return result;
}

bool LightingSurfaceFacesLight(FormSurface s, float3 l, float3 v)
{
#if FORM_SURFACE_COMPLEX
    [branch]
    if (FormSurfaceIsComplex(s))
    {
        bool faces = false;
        [unroll]
        for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
        {
            const float3 n = MaterialsLightingStoredNormal(s.lit.closures[i]);
            // A closure with a transmission lobe (OP10.5) also sees a light behind it.
#if SLAB_SURFACE_TRANSMISSION
            const bool lit = dot(n, l) > 0.0f || (s.lit.transmitting & (1u << i)) != 0u;
#else
            const bool lit = dot(n, l) > 0.0f;
#endif
            faces = faces || (s.lit.closures[i].weight > 0.0f && lit && dot(n, v) > 0.0f);
        }
        return faces;
    }
#endif
    const float3 normal = FormSurfaceSimple(s).normal;
    return dot(normal, l) > 0.0f && dot(normal, v) > 0.0f;
}

SlabSurfaceResponse LightingSurfaceEvaluate(FormSurface s, float3 l, float3 v)
{
#if FORM_SURFACE_COMPLEX
    [branch]
    if (FormSurfaceIsComplex(s))
    {
        SlabSurfaceResponse r = MaterialsLightingEvaluate(s.lit, l, v);
#if SLAB_SURFACE_TRANSMISSION
        // Raster's lobes are two: transmission (OP10.5, diffuse) joins the diffuse, which the light loop and stochastic
        // lighting's demodulation take.
        r.diffuse += r.transmission;
        r.transmission = 0.0f.xxx;
#endif
        return r;
    }
#endif
    return MaterialsLightingSimple(FormSurfaceSimple(s), l, v);
}

// Whether the surface lights l from behind (OP10.5): some closure with a transmission lobe has l below its horizon. The light's
// shadow lookup then starts on that side (lighting.hlsli AccumulateDirectLight).
bool LightingSurfaceBackLit(FormSurface s, float3 l)
{
#if FORM_SURFACE_COMPLEX && SLAB_SURFACE_TRANSMISSION
    [branch]
    if (FormSurfaceIsComplex(s) && s.lit.transmitting != 0u)
    {
        bool front = false;
        [unroll]
        for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
        {
            front = front || (s.lit.closures[i].weight > 0.0f && dot(MaterialsLightingStoredNormal(s.lit.closures[i]), l) > 0.0f);
        }
        return !front;
    }
#endif
    return false;
}

float3 LightingSurfaceEmission(FormSurface s, float3 v)
{
    return s.emission;
}

// One closure's split sum (Karis 2013): the environment's radiance over the lobe times the lobe's directional albedo
// (`albedo`, at the view) and its transfer. The split sum treats the radiance as constant over the lobe, so a constant
// environment returns exactly the albedo. Diffuse: the order-2 SH irradiance at the closure's normal (bent toward the
// screen-space bent normal for closures in no top) over pi. Specular: the prefiltered environment at the closure's dominant
// direction and roughness, or the sheen's filtered importance samples (SlabSheenPrefilteredRadiance); the traced closure takes
// the screen-space or ray traced reflection sample instead when the caller has one. AO: the diffuse AO through Jimenez's
// multi-bounce on the diffuse, Lagarde's specular occlusion with multi-bounce on F0.
void FormSurfaceClosureIBL(SlabSurfaceClosure closure, SlabSurfaceResponse albedo, SlabSurfaceResponse through, bool bend, bool traced, float3 v, float3 bentNormal,
    float diffuseAO, uint environmentIndex, bool diffuse, bool specular, bool hasTracedSample, float3 tracedSample, bool shaped, SlabFrame lobeFrame, float2 lobeAlphas,
    float3 glint, inout SlabLightingResponse result)
{
    const float muV = dot(closure.normal, v);
    if (muV <= 0.0f)
    {
        return;
    }
    StructuredBuffer<EnvironmentInfo> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::InfoBuffer)];
    const SlabClosureShape shape = SlabClosureKindShape(closure);
    if (diffuse && SlabClosureKindLobeEligible(closure, SLAB_LOBE_DIFFUSE))
    {
        const float3 irradianceNormal = bend ? normalize(closure.normal + bentNormal) : closure.normal;
        float3 scattered = max(irradianceSH(irradianceNormal, environmentIndex), 0.0f) * Fd_Lambert() * albedo.diffuse * through.diffuse;
        // The multi-bounce curve contains the visibility itself.
        multiBounceAO(diffuseAO, shape.diffuseColor, scattered);
        result.diffuse += scattered;
    }
    if (specular)
    {
        const float perceptualRoughness = shape.roughness;
        const float alpha = perceptualRoughness * perceptualRoughness;
        float3 radiance;
        if (hasTracedSample && traced)
        {
            radiance = tracedSample;
        }
        else if (closure.kind == SLAB_CLOSURE_KIND_FUZZ)
        {
            radiance = SlabSheenPrefilteredRadiance(closure, v, environments[environmentIndex].prefilteredCubemapDescriptorIndex);
        }
        else if (shaped)
        {
            // A Frame extension's anisotropic lobe (OP10.1): taps along its major axis (IBL.hlsli).
            radiance = prefilteredRadianceAnisotropic(lobeFrame.t, lobeFrame.b, lobeFrame.n, v, lobeAlphas,
                environments[environmentIndex].prefilteredCubemapDescriptorIndex);
        }
        else
        {
            const float3 r = getReflectedVector(reflect(-v, closure.normal), closure.normal, alpha);
            radiance = prefilteredRadiance(r, perceptualRoughness, environments[environmentIndex].prefilteredCubemapDescriptorIndex);
        }
        float3 reflected = radiance * glint * albedo.specular * through.specular;
        multiBounceSpecularAO(computeSpecularAO(muV, diffuseAO, alpha), shape.specularColor, reflected);
        result.specular += reflected;
    }
}

// D160: 1 where a specular transmission's background comes from the screen (CLod's forward bucket, clodHostShade.hlsli).
#ifndef FORM_SURFACE_SPECULAR_THROUGH_SCREEN
#define FORM_SURFACE_SPECULAR_THROUGH_SCREEN 0
#endif
// A glint's image-based light (OP10.3, W136; owner OP10 Q12 (b)), off by default: on the optical-glint profiler case (a glinty
// card filling the screen) it raises deferred shading from 4.1 to 14.7 ms and stochastic's from 2.5 to 14.0 ms (run
// 20261217_235433), for glint-ibl's sparse sphere sparkling 0.163 against path tracing's 0.310 (0.001 off); fold's M_fold_argmax
// does not move (W136, W175). Define it to 1 to measure or use it.
#ifndef FORM_SURFACE_GLINT_IBL
#define FORM_SURFACE_GLINT_IBL 0
#endif
#if FORM_SURFACE_COMPLEX && FORM_SURFACE_GLINT_IBL
// The factor on its closure's split sum, the ratio of
// sum_k S(h_k) L(l_k) to sum_k L(l_k) over FORM_SURFACE_GLINT_IBL_TAPS stratified samples of the closure's smooth specular lobe
// (its visible normals, as the path tracer samples it), each L a lookup of the prefiltered environment at the footprint of its
// sample's share of the lobe (filtered importance sampling, as the sheen's). S is the Distribution extension's factor
// (MaterialsLightingExtension: 1 + strength (S - 1)). Where S is 1 the factor is exactly 1, so the smooth split sum is kept; the
// glints follow the environment's bright directions through L. Deterministic per pixel: the glint's lattice varies S between
// pixels, the taps do not move between frames. Kneiphof and Klein 2025 (Q12 (a)) needs the facet count over a solid angle,
// which this NDF does not give in constant time (plan §11.7, As built OP10.3).
#define FORM_SURFACE_GLINT_IBL_TAPS 4u

float3 FormSurfaceGlintImageFactor(MaterialsLightingSurface lit, uint bit, SlabSurfaceClosure closure, float3 v, uint cubemap)
{
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 vl = SlabToLocal(frame, v);
    float3 weighted = 0.0f.xxx;
    float3 plain = 0.0f.xxx;
    [loop]
    for (uint k = 0; k < FORM_SURFACE_GLINT_IBL_TAPS; ++k)
    {
        const float2 u = float2((float(k) + 0.5f) / float(FORM_SURFACE_GLINT_IBL_TAPS), frac(0.5f + float(k) * 0.6180339887f));
        const float3 l = SlabClosureKindSampleLocal(closure, vl, u, SLAB_LOBE_SPECULAR);
        if (l.z <= 0.0f)
        {
            continue;
        }
        const float pdf = SlabClosureKindPdfLocal(closure, l, vl, SLAB_LOBE_SPECULAR);
        const float alpha = clamp(sqrt(1.0f / (float(FORM_SURFACE_GLINT_IBL_TAPS) * max(pdf, 1.0e-6f) * PI)), 0.02f, 1.0f);
        const float3 world = SlabToWorld(frame, l);
        const float3 radiance = prefilteredRadiance(world, sqrt(alpha), cubemap);
        weighted += MaterialsLightingExtension(lit, bit, world, v) * radiance;
        plain += radiance;
    }
    return (weighted + 1.0e-6f) / (plain + 1.0e-6f);
}
#endif

SlabLightingResponse LightingSurfaceIBL(FormSurface s, float3 v, float3 bentNormal, float diffuseAO, uint environmentIndex, bool diffuse,
    bool specular, bool hasTracedSample, float3 tracedSample)
{
    SlabLightingResponse result;
    result.diffuse = 0.0f.xxx;
    result.specular = 0.0f.xxx;
#if FORM_SURFACE_COMPLEX
    [branch]
    if (FormSurfaceIsComplex(s))
    {
        // Each cover's mean transmission for the diffuse lobes, once.
        float3 tauMean[MATERIALS_LIGHTING_MAX_CLOSURES];
        MaterialsLightingCoverMeanTransmission(s.lit, tauMean);
        // Every closure's transfer first, over its own terms alone: the terms and the covers are not needed past here, and holding them
        // through the lookups below spilled registers (3 closures: Materials_Budget_Study.md section 2).
        SlabSurfaceResponse through[MATERIALS_LIGHTING_MAX_CLOSURES];
        [unroll]
        for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
        {
            through[c] = MaterialsLightingImageTransfer(s.lit, c, v, tauMean);
        }
        // One call site in a loop (the closure body is large); the closure's inputs are selected.
        [loop]
        for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
        {
            // Its Fresnel and Frame extensions baked in (MaterialsLightingImageClosure); a Fresnel extension's
            // albedo at the view (MaterialsLightingImageAlbedo).
            const SlabSurfaceClosure closure = MaterialsLightingImageClosure(s.lit, i);
            if (!(closure.weight > 0.0f))
            {
                continue;
            }
            SlabFrame lobeFrame;
            float2 lobeAlphas;
            const bool shaped = MaterialsLightingClosureLobe(s.lit, i, lobeFrame, lobeAlphas);
            float3 glint = 1.0f.xxx;
#if FORM_SURFACE_GLINT_IBL
            const uint glintBit = MaterialsLightingDistributionBit(s.lit, i);
            [branch]
            if (specular && glintBit != MATERIALS_LIGHTING_NO_EXTENSION && closure.kind == SLAB_CLOSURE_KIND_SLAB && !(hasTracedSample && i == s.traced))
            {
                StructuredBuffer<EnvironmentInfo> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::InfoBuffer)];
                glint = FormSurfaceGlintImageFactor(s.lit, glintBit, closure, v, environments[environmentIndex].prefilteredCubemapDescriptorIndex);
            }
#endif
            const SlabSurfaceResponse imageAlbedo = MaterialsLightingImageAlbedo(s.lit, i, closure, dot(closure.normal, v));
#if SLAB_SURFACE_TRANSMISSION
            // Diffuse transmission (OP10.5): the irradiance from behind, on -N, through its albedo and the view side's attenuation.
            // A specular transmission (p2.w < 0, OP10.9) takes it here too, except where its background comes from the screen
            // (FORM_SURFACE_SPECULAR_THROUGH_SCREEN: CLod's forward bucket, clodHostShade.hlsli; D160).
            [branch]
            if (diffuse && (s.lit.transmitting & (1u << i)) != 0u && dot(closure.normal, v) > 0.0f
#if FORM_SURFACE_SPECULAR_THROUGH_SCREEN
                && closure.p2.w >= 0.0f
#endif
                )
            {
                result.diffuse += max(irradianceSH(-closure.normal, environmentIndex), 0.0f) * Fd_Lambert() * imageAlbedo.transmission
                    * MaterialsLightingTransmissionTransfer(s.lit, i);
            }
#endif
            SlabSurfaceResponse transfer = through[0];
            [unroll]
            for (uint k = 1; k < MATERIALS_LIGHTING_MAX_CLOSURES; ++k)
            {
                if (i == k)
                {
                    transfer = through[k];
                }
            }
            FormSurfaceClosureIBL(closure, imageAlbedo, transfer, (s.baseMask & (1u << i)) != 0u, i == s.traced, v,
                bentNormal, diffuseAO, environmentIndex, diffuse, specular, hasTracedSample, tracedSample, shaped, lobeFrame, lobeAlphas, glint, result);
        }
        return result;
    }
#endif
    SlabSurfaceResponse one;
    one.diffuse = 1.0f.xxx;
    one.specular = 1.0f.xxx;
    one.transmission = 1.0f.xxx;
    const SlabSurfaceClosure simple = FormSurfaceSimple(s);
    FormSurfaceClosureIBL(simple, SlabClosureKindAlbedo(simple, dot(simple.normal, v)), one, true, true, v, bentNormal, diffuseAO, environmentIndex, diffuse, specular, hasTracedSample, tracedSample, false, SlabMakeFrame(simple.normal), 0.0f.xx,
        1.0f.xxx, result);
    return result;
}

// The stochastic selection's importance proxy (SlabSurfaceMakeGuide's, per closure: directional albedos at V with the transfer). A
// closure with Fresnel or Frame extensions is read baked (MaterialsLightingImageClosure, OP10.1): an anisotropic lobe at its RMS
// roughness. It is evaluated per candidate light, so everything that does not depend on the light is folded into it here.
struct FormSurfaceGuideClosure
{
    float3 normal;
    float alpha2;       // the GGX lobe's alpha squared
    float maskingV;     // 1 + Smith lambda at V
    float diffuse;      // the Lambert lobes' luminance over pi: above the horizon,
    float transmission; // and below it (OP10.5)
    float specular;     // the specular lobe's luminance over Ess(mu_v), times alpha^2 / (4 pi mu_v)
};

struct FormSurfaceGuide
{
    FormSurfaceGuideClosure closures[FORM_SURFACE_MAX_CLOSURES];
    uint closureCount;
};

// All zero for a closure that faces away: it adds nothing.
FormSurfaceGuideClosure FormSurfaceMakeGuideClosure(SlabSurfaceClosure closure, SlabSurfaceResponse through, float3 v)
{
    FormSurfaceGuideClosure g = (FormSurfaceGuideClosure)0;
    g.normal = closure.normal;
    g.alpha2 = 1.0f;
    g.maskingV = 1.0f;
    const float muV = dot(closure.normal, v);
    if (muV > 0.0f && closure.weight > 0.0f)
    {
        const SlabSurfaceResponse a = SlabClosureKindAlbedo(closure, muV);
        const float roughness = SlabClosureKindShape(closure).roughness;
        const float alpha = roughness * roughness;
        g.alpha2 = alpha * alpha;
        g.maskingV = 1.0f + SlabSmithLambda(alpha, muV);
        g.diffuse = SlabLuminance(a.diffuse * through.diffuse) * SLAB_INV_PI;
        g.specular = SlabLuminance(a.specular * through.specular) * SlabClosureKindGuideInverseEss(closure, muV) * g.alpha2 * SLAB_INV_PI / (4.0f * muV);
#if SLAB_SURFACE_TRANSMISSION
        g.transmission = SlabLuminance(a.transmission * through.transmission) * SLAB_INV_PI;
#endif
    }
    return g;
}

FormSurfaceGuide FormSurfaceMakeGuide(FormSurface s, float3 v)
{
    FormSurfaceGuide guide = (FormSurfaceGuide)0;
#if FORM_SURFACE_COMPLEX
    [branch]
    if (FormSurfaceIsComplex(s))
    {
        guide.closureCount = MATERIALS_LIGHTING_MAX_CLOSURES;
        // Image-based light's transfers, first and unrolled for the same reason (LightingSurfaceIBL).
        float3 tauMean[MATERIALS_LIGHTING_MAX_CLOSURES];
        MaterialsLightingCoverMeanTransmission(s.lit, tauMean);
        SlabSurfaceResponse through[MATERIALS_LIGHTING_MAX_CLOSURES];
        [unroll]
        for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
        {
            through[c] = MaterialsLightingImageTransfer(s.lit, c, v, tauMean);
#if SLAB_SURFACE_TRANSMISSION
            // The transmission lobe's view-side attenuation (OP10.5), for the closures that have one.
            [branch]
            if ((s.lit.transmitting & (1u << c)) != 0u)
            {
                through[c].transmission = MaterialsLightingTransmissionTransfer(s.lit, c);
            }
#endif
        }
        [loop]
        for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
        {
            SlabSurfaceResponse transfer = through[0];
            [unroll]
            for (uint j = 1; j < MATERIALS_LIGHTING_MAX_CLOSURES; ++j)
            {
                if (i == j)
                {
                    transfer = through[j];
                }
            }
            const FormSurfaceGuideClosure g = FormSurfaceMakeGuideClosure(MaterialsLightingImageClosure(s.lit, i), transfer, v);
            [unroll]
            for (uint k = 0; k < MATERIALS_LIGHTING_MAX_CLOSURES; ++k)
            {
                if (i == k)
                {
                    guide.closures[k] = g;
                }
            }
        }
        return guide;
    }
#endif
    SlabSurfaceResponse one;
    one.diffuse = 1.0f.xxx;
    one.specular = 1.0f.xxx;
    one.transmission = 1.0f.xxx;
    guide.closureCount = 1u;
    guide.closures[0] = FormSurfaceMakeGuideClosure(FormSurfaceSimple(s), one, v);
    return guide;
}

// SlabSurfaceGuideImportance's value over a FormSurfaceGuide.
float FormSurfaceGuideImportance(FormSurfaceGuide guide, float3 l, float3 v)
{
    const float3 h = normalize(l + v);
    float importance = 0.0f;
    [unroll]
    for (uint i = 0; i < FORM_SURFACE_MAX_CLOSURES; ++i)
    {
        if (i >= guide.closureCount)
        {
            break;
        }
        const FormSurfaceGuideClosure g = guide.closures[i];
        const float muL = dot(g.normal, l);
        if (muL <= 0.0f)
        {
            importance += g.transmission * -muL; // the stochastic selection weighs lights behind it (OP10.5)
            continue;
        }
        // GGX with h's part across the normal taken as a vector: 1 - muH^2 loses a smooth lobe's peak.
        const float muH = dot(g.normal, h);
        const float3 across = h - g.normal * muH;
        const float d = dot(across, across) + muH * muH * g.alpha2;
        const float muL2 = max(muL * muL, 1.0e-12f);
        const float lambdaL = 0.5f * (-1.0f + sqrt(1.0f + g.alpha2 * max(1.0f - muL2, 0.0f) / muL2));
        importance += g.diffuse * muL + g.specular / (d * d * (g.maskingV + lambdaL));
    }
    return importance;
}

#endif // FORM_SURFACE_HLSLI
