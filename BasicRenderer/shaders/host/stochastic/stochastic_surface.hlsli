#ifndef HOST_STOCHASTIC_SURFACE_HLSLI
#define HOST_STOCHASTIC_SURFACE_HLSLI

// BasicRenderer's stochastic.surface: the primary surface and how light reflects from it, for the stochastic lighting module
// (Plugins/StochasticLighting). Included from StochasticShaders/include/stochasticCommon.hlsli (STOCHASTIC_USES_SURFACE), after
// StochasticHost/stochastic_lights.hlsli.
//
// The surface is the pixel's stored surface (storage layout 7), loaded exactly as the deferred pass loads it (FormSurfaceLoad,
// include/slab/formSurface.hlsli; any lighting class, a runtime branch between the simple closure and the general form), and a
// light's contribution is the deferred light loop's own: LightingSurfaceEvaluate times the incident radiance. Selection's
// importance is FormSurfaceMakeGuide's mixture (every contributing closure has support); the guide's per-light term is the exact
// contribution of the surface it loads, so the guide has no faster term (StochasticHostGuideFast is false). A transmitting pixel
// loaded as its one-slab projection, which has no transmission, adds a term for the light from behind. The demodulation albedos are the DiffuseAlbedo and SpecularAlbedo
// inputs at the pixel, the slab's summed directional albedos (P4.7); demodulation and remodulation divide and multiply by the
// same values, so the mean does not depend on them.
//
//   StochasticHostSurface                                 FragmentInfo, the slab surface and its importance proxy
//   bool StochasticHostLoadSurface(uint2 pixel, float3 positionVS, float3 positionWS, float3 viewDirWS, out surface)
//   uint StochasticHostSurfaceClass(uint2 pixel)          STOCHASTIC_SURFACE_CLASS: 1 simple; without closure extensions, 2 one
//                                                         closure, 3 up to 2 and 5 up to 4; with them, 4 up to 2 and 6 up to 4
//   float3 StochasticHostSurfaceNormal(surface)           the shading normal (world space, unit)
//   void StochasticHostSurfaceAlbedo(surface, out float3 diffuse, out float3 specular)   equal to the DiffuseAlbedo and
//                                                         SpecularAlbedo inputs (BaseColorOpacity.rgb, SpecularAo.rgb)
//   StochasticHostSurface StochasticHostSurfaceWithNormal(surface, float3 normal)
//   bool StochasticHostEvaluateLight(surface, light, out float3 diffuse, out float3 specular)   unshadowed; false out of range
//   bool StochasticHostLightImportance(surface, light, out float value)   selection's cheap stand-in; false where it is 0
//   StochasticHostGuideContext, StochasticHostMakeGuideContext(surface)   the guide's per-pixel terms (the light from behind)
//   bool StochasticHostSurfaceTransmits(surface)          whether light from behind the surface can reach the viewer
//   bool StochasticHostGuideFast(surface, bool farField)  whether the guide's fast term matches the full one here (never)
//   bool StochasticHostEvaluateLightGuide(surface, context, light, bool fast, out diffuse, out specular, out float3 incident,
//       out float3 toLight)                               the guide's term, the light's incident radiance and direction
//   void StochasticHostEvaluateDirectionalGuide(surface, context, float3 toLight, float radiance, bool fast, out diffuse,
//       out specular)                                     the guide's term for light of luminance radiance from toLight
//
// The resources it reads are declared by BrStochastic's declareSurface (src/Integrations/Stochastic/BrStochastic.cpp).

#ifndef LIGHTING_NO_VIRTUAL_SHADOW_MAPS
#define LIGHTING_NO_VIRTUAL_SHADOW_MAPS 1
#endif
// Stored surfaces (BrStochastic's declareSurface declares Materials::Slab::* and the surface).
#ifndef LIGHTING_SLAB_SURFACES
#define LIGHTING_SLAB_SURFACES 1
#endif
#define MATERIALS_STORED_LAYER_SCALES 1 // every pixel is a stored one (layout 13)
#ifndef LIGHTING_FORM_SURFACES
#define LIGHTING_FORM_SURFACES 1
#endif
// The module's simple-class permutation (Options::surfaceClasses) loads the simple class only (formSurface.hlsli).
#if defined(STOCHASTIC_SURFACE_CLASS) && STOCHASTIC_SURFACE_CLASS == 1 && !defined(FORM_SURFACE_CLASS)
#define FORM_SURFACE_CLASS 2
// The simple class's closure holds no transmission (OP10.5).
#define SLAB_SURFACE_TRANSMISSION 0
#endif
// Class 2 holds one closure (one with an F90 of its own is not simple). Classes 3 and 4 hold 2 closures: sized for 3, selection cost twice as much on full-screen haze or film (D176). Classes 5 and 6
// are the wide ones. Selection's hold 4: its surface is the estimate's (f V / p), so a projection there changes the result. The
// guide's (the paired ratio's alone: Options::simpleSurfaceGuides) hold 3 and take 4 by their simple projection
// (docs/material/Materials_Program_Bins.md). Classes 2, 3 and 5 get no pixel with a closure extension, so selection leaves the
// extension code out: about a quarter of a layered pixel's selection. The guide keeps it, as its groups mix classes.
#if defined(STOCHASTIC_SURFACE_CLASS) && !defined(MATERIALS_FORM_MAX_CLOSURES)
#if STOCHASTIC_SURFACE_CLASS == 2
#define MATERIALS_FORM_MAX_CLOSURES 1
#elif STOCHASTIC_SURFACE_CLASS == 3 || STOCHASTIC_SURFACE_CLASS == 4
#define MATERIALS_FORM_MAX_CLOSURES 2
#elif STOCHASTIC_SURFACE_CLASS >= 5 && !defined(STOCHASTIC_SURFACE_GUIDES)
#define MATERIALS_FORM_MAX_CLOSURES 4
#endif
#endif
#if defined(STOCHASTIC_SURFACE_CLASS) && !defined(STOCHASTIC_SURFACE_GUIDES) && !defined(FORM_SURFACE_EXTENSIONS)
#if STOCHASTIC_SURFACE_CLASS == 2 || STOCHASTIC_SURFACE_CLASS == 3 || STOCHASTIC_SURFACE_CLASS == 5
#define FORM_SURFACE_EXTENSIONS 0
#endif
#endif

#include "include/slab/formPermutation.hlsli"
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "include/lighting.hlsli"
#include "StochasticHost/stochastic_lights.hlsli"

struct StochasticHostSurface
{
    FragmentInfo fragment;
    float3 position;
    FormSurface formSurface;
    FormSurfaceGuide formGuide; // FormSurfaceMakeGuide at the view: the importance proxy, built once per pixel
};

bool StochasticHostLoadSurface(uint2 pixel, float3 positionVS, float3 positionWS, float3 viewDirWS, out StochasticHostSurface surface)
{
    surface = (StochasticHostSurface)0;
    // A domain pixel (layout 5, P5b.3) is its contributor's to light: no surface for stochastic lighting, as for background.
    const uint header = FormSurfaceHeader(pixel);
    if (MaterialsClassifyHeader(header) < MATERIALS_LIGHTING_SIMPLE)
    {
        return false;
    }
    GetFragmentInfoCanonicalSurface(pixel, viewDirWS, positionVS, positionWS, SCREEN_SPACE_AO_MODE_OFF, surface.fragment);
    surface.position = positionWS;
    FormSurfaceLoad(surface.fragment, header, surface.formSurface);
    surface.formGuide = FormSurfaceMakeGuide(surface.formSurface, surface.fragment.viewWS);
    return true;
}

uint StochasticHostSurfaceClass(uint2 pixel)
{
    const uint header = FormSurfaceHeader(pixel);
    if (MaterialsClassifyHeader(header) <= MATERIALS_LIGHTING_SIMPLE)
    {
        return 1u;
    }
    const uint closures = MaterialsHeaderClosures(header);
    const bool extensions = MaterialsHeaderHasExtensions(header);
    if (closures == 1u && !extensions)
    {
        return 2u;
    }
    return (closures > 2u ? 5u : 3u) + (extensions ? 1u : 0u);
}

float3 StochasticHostSurfaceNormal(StochasticHostSurface surface)
{
    return surface.fragment.normalWS;
}

// GetFragmentInfoCanonicalSurface's diffuseColor and F0 are exactly BaseColorOpacity.rgb and SpecularAo.rgb squared (BF-21) at the pixel, as the module loads them.
void StochasticHostSurfaceAlbedo(StochasticHostSurface surface, out float3 diffuse, out float3 specular)
{
    diffuse = surface.fragment.diffuseColor;
    specular = surface.fragment.F0;
}

StochasticHostSurface StochasticHostSurfaceWithNormal(StochasticHostSurface surface, float3 normal)
{
    StochasticHostSurface result = surface;
    result.fragment.normalWS = normal;
    result.fragment.NdotV = max(MIN_N_DOT_V, dot(normal, result.fragment.viewWS));
    result.fragment.reflectedWS = reflect(-result.fragment.viewWS, normal);
    // Every closure and cover on the given normal.
    result.formSurface = FormSurfaceWithNormal(surface.formSurface, normal);
    result.formGuide = FormSurfaceMakeGuide(result.formSurface, result.fragment.viewWS);
    return result;
}

// A light's contribution: f cos per closure, cover transfer included, times its incident radiance, as the deferred light loop
// has it (lighting.hlsli AccumulateDirectLight).
DirectLightContribution StochasticBrSlabContribution(LightFragmentData data, StochasticHostSurface surface)
{
    const SlabSurfaceResponse response = LightingSurfaceEvaluate(surface.formSurface, data.lightToFrag, surface.fragment.viewWS);
    const float3 radiance = LightIncidentRadiance(data);
    DirectLightContribution result = (DirectLightContribution)0;
    result.diffuse = response.diffuse * radiance;
    result.specular = response.specular * radiance;
    result.total = result.diffuse + result.specular;
    return result;
}

bool StochasticHostEvaluateLight(StochasticHostSurface surface, LightInfo light, out float3 diffuse, out float3 specular)
{
    diffuse = 0.0f;
    specular = 0.0f;
    const LightFragmentData data = EvaluateLightAtPoint(light, surface.position);
    if (!LightInRange(light, data))
    {
        return false;
    }
    const DirectLightContribution contribution = StochasticBrSlabContribution(data, surface);
    diffuse = contribution.diffuse;
    specular = contribution.specular;
    return true;
}

// The closures' mixture (FormSurfaceGuideImportance) times the unshadowed radiance: positive wherever any closure's
// contribution is.
bool StochasticHostLightImportance(StochasticHostSurface surface, LightInfo light, out float value)
{
    value = 0.0f;
    const LightFragmentData data = EvaluateLightAtPoint(light, surface.position);
    if (!LightInRange(light, data))
    {
        return false;
    }
    value = StochasticLuminance(LightIncidentRadiance(data)) * FormSurfaceGuideImportance(surface.formGuide, data.lightToFrag, surface.fragment.viewWS);
    return value > 0.0f;
}

// ---- The guide's term (stochasticGuide.hlsl): the exact contribution of the loaded surface, and for a transmitting pixel loaded as
// its one-slab projection a term for the transmitted light. Shading writes a lobe whose guide is 0 as 0, so without it a pixel lit
// only from behind would lose its light.

// The encoder sets the header's bit for diffuse and specular transmission and for thin sheets (surfaceRecord.hlsli).
bool StochasticHostSurfaceTransmits(StochasticHostSurface surface)
{
    return (FormSurfaceHeader(uint2(surface.fragment.pixelCoords)) & MATERIALS_HEADER_TRANSMISSION) != 0u;
}

struct StochasticHostGuideContext
{
    float3 behindAlbedo; // what the light from behind is weighted by; 0 where the surface's own response has all of the light
};

// Diffuse, as raster's transmission lobe is, by the albedo the denoiser divides by: the stored projection has no transmission albedo,
// and in the guide's domain (demodulated) the term is then the irradiance on the far side.
StochasticHostGuideContext StochasticHostMakeGuideContext(StochasticHostSurface surface)
{
#if FORM_SURFACE_COMPLEX
    const bool projected = surface.formSurface.lightingClass == MATERIALS_LIGHTING_SIMPLE; // a tree wider than the permutation's
#else
    const bool projected = true;
#endif
    StochasticHostGuideContext context;
    context.behindAlbedo = projected && StochasticHostSurfaceTransmits(surface)
        ? max(surface.fragment.diffuseColor, STOCHASTIC_DEMODULATION_FLOOR) : 0.0f.xxx;
    return context;
}

// The least cosine of the term for the light from behind: a transmitting closure's own normal can have a light behind it that the
// projection's normal has in front.
static const float STOCHASTIC_BR_BEHIND_MIN_COSINE = 0.05f;

float3 StochasticBrGuideBehind(StochasticHostSurface surface, StochasticHostGuideContext context, float3 toLight, float3 radiance)
{
    return context.behindAlbedo * radiance * (max(-dot(surface.fragment.normalWS, toLight), STOCHASTIC_BR_BEHIND_MIN_COSINE) * (1.0f / STOCHASTIC_PI));
}

// There is one term, the exact one, so the guide never takes a fast one (a constant: the guide compiles one walk).
bool StochasticHostGuideFast(StochasticHostSurface surface, bool farField)
{
    return false;
}

bool StochasticHostEvaluateLightGuide(StochasticHostSurface surface, StochasticHostGuideContext context, LightInfo light, bool fast,
    out float3 diffuse, out float3 specular, out float3 incident, out float3 toLight)
{
    diffuse = 0.0f;
    specular = 0.0f;
    incident = 0.0f;
    toLight = 0.0f;
    const LightFragmentData data = EvaluateLightAtPoint(light, surface.position);
    if (!LightInRange(light, data))
    {
        return false;
    }
    const DirectLightContribution contribution = StochasticBrSlabContribution(data, surface);
    specular = contribution.specular;
    incident = LightIncidentRadiance(data);
    toLight = data.lightToFrag;
    diffuse = contribution.diffuse + StochasticBrGuideBehind(surface, context, toLight, incident);
    return true;
}

void StochasticHostEvaluateDirectionalGuide(StochasticHostSurface surface, StochasticHostGuideContext context, float3 toLight, float radiance,
    bool fast, out float3 diffuse, out float3 specular)
{
    LightFragmentData data = (LightFragmentData)0;
    data.lightType = LIGHT_TYPE_DIRECTIONAL;
    data.lightColor = 1.0f;
    data.intensity = radiance;
    data.lightToFrag = toLight;
    data.attenuation = 1.0f;
    data.spotAttenuation = 1.0f;
    const DirectLightContribution contribution = StochasticBrSlabContribution(data, surface);
    diffuse = contribution.diffuse + StochasticBrGuideBehind(surface, context, toLight, radiance.xxx);
    specular = contribution.specular;
}

#endif // HOST_STOCHASTIC_SURFACE_HLSLI
