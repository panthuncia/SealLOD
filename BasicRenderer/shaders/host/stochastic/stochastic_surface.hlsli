#ifndef HOST_STOCHASTIC_SURFACE_HLSLI
#define HOST_STOCHASTIC_SURFACE_HLSLI

// BasicRenderer's stochastic.surface: the primary surface and how light reflects from it, for the stochastic lighting module
// (Plugins/StochasticLighting). Included from StochasticShaders/include/stochasticCommon.hlsli (STOCHASTIC_USES_SURFACE), after
// StochasticHost/stochastic_lights.hlsli.
//
// The surface is the pixel's slab surface, rebuilt from storage exactly as the deferred pass rebuilds it (LoadSlabLightingSurface,
// docs/material/Slab_Implementation_Plan.md P4.3), and a light's contribution is the deferred light loop's own: the closure sum
// SlabSurfaceEvaluate times the incident radiance. Selection's importance is SlabSurfaceMakeGuide's mixture (every contributing
// closure has support); the guide's per-light term is the exact contribution, so the guide has no faster term
// (StochasticHostGuideFast is false) and no per-pixel context. The demodulation albedos are the DiffuseAlbedo and SpecularAlbedo
// inputs at the pixel, the slab's summed directional albedos (P4.7); demodulation and remodulation divide and multiply by the
// same values, so the mean does not depend on them.
//
//   StochasticHostSurface                                 FragmentInfo, the slab surface and its importance proxy
//   bool StochasticHostLoadSurface(uint2 pixel, float3 positionVS, float3 positionWS, float3 viewDirWS, out surface)
//   float3 StochasticHostSurfaceNormal(surface)           the shading normal (world space, unit)
//   void StochasticHostSurfaceAlbedo(surface, out float3 diffuse, out float3 specular)   equal to the DiffuseAlbedo and
//                                                         SpecularAlbedo inputs (BaseColorOpacity.rgb, SpecularAo.rgb)
//   StochasticHostSurface StochasticHostSurfaceWithNormal(surface, float3 normal)
//   bool StochasticHostEvaluateLight(surface, light, out float3 diffuse, out float3 specular)   unshadowed; false out of range
//   bool StochasticHostLightImportance(surface, light, out float value)   selection's cheap stand-in; false where it is 0
//   StochasticHostGuideContext, StochasticHostMakeGuideContext(surface)   the guide's per-pixel terms (none)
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
// Slab surfaces (BrStochastic's declareSurface declares Materials::Slab::*).
#ifndef LIGHTING_SLAB_SURFACES
#define LIGHTING_SLAB_SURFACES 1
#endif

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "include/lighting.hlsli"
#include "StochasticHost/stochastic_lights.hlsli"

struct StochasticHostSurface
{
    FragmentInfo fragment;
    float3 position;
    SlabSurface slabSurface;
    SlabSurfaceGuide slabGuide; // SlabSurfaceMakeGuide at the view: the importance proxy, built once per pixel
};

bool StochasticHostLoadSurface(uint2 pixel, float3 positionVS, float3 positionWS, float3 viewDirWS, out StochasticHostSurface surface)
{
    surface = (StochasticHostSurface)0;
    // A domain pixel (layout 5, P5b.3) is its contributor's to light: no surface for stochastic lighting, as for background.
    if (SlabLightingPixelIsDomain(pixel))
    {
        return false;
    }
    GetFragmentInfoCanonicalSurface(pixel, viewDirWS, positionVS, positionWS, SCREEN_SPACE_AO_MODE_OFF, surface.fragment);
    surface.position = positionWS;
    // A pixel the header does not cover has no closure to light.
    if (!LoadSlabLightingSurface(surface.fragment, surface.slabSurface))
    {
        return false;
    }
    surface.slabGuide = SlabSurfaceMakeGuide(surface.slabSurface, surface.fragment.viewWS);
    return true;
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
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        result.slabSurface.closures[i].normal = normal;
    }
    [unroll]
    for (uint k = 0; k < SLAB_SURFACE_MAX_COVERS; ++k)
    {
        result.slabSurface.covers[k].normal = normal;
    }
    result.slabGuide = SlabSurfaceMakeGuide(result.slabSurface, result.fragment.viewWS);
    return result;
}

// A light's contribution: f cos per closure, cover transfer included, times its incident radiance, as the deferred light loop
// has it (lighting.hlsli AccumulateDirectLight).
DirectLightContribution StochasticBrSlabContribution(LightFragmentData data, StochasticHostSurface surface)
{
    const SlabSurfaceResponse response = SlabSurfaceEvaluate(surface.slabSurface, data.lightToFrag, surface.fragment.viewWS);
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

// The closures' mixture (SlabSurfaceGuideImportance) times the unshadowed radiance: positive wherever any closure's
// contribution is.
bool StochasticHostLightImportance(StochasticHostSurface surface, LightInfo light, out float value)
{
    value = 0.0f;
    const LightFragmentData data = EvaluateLightAtPoint(light, surface.position);
    if (!LightInRange(light, data))
    {
        return false;
    }
    value = StochasticLuminance(LightIncidentRadiance(data)) * SlabSurfaceGuideImportance(surface.slabGuide, data.lightToFrag, surface.fragment.viewWS);
    return value > 0.0f;
}

// ---- The guide's term (stochasticGuide.hlsl): the exact contribution. It needs nothing per pixel beyond the surface.

struct StochasticHostGuideContext
{
};

StochasticHostGuideContext StochasticHostMakeGuideContext(StochasticHostSurface surface)
{
    return (StochasticHostGuideContext)0;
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
    diffuse = contribution.diffuse;
    specular = contribution.specular;
    incident = LightIncidentRadiance(data);
    toLight = data.lightToFrag;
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
    diffuse = contribution.diffuse;
    specular = contribution.specular;
}

#endif // HOST_STOCHASTIC_SURFACE_HLSLI
