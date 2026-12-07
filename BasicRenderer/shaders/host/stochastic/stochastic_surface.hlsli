#ifndef HOST_STOCHASTIC_SURFACE_HLSLI
#define HOST_STOCHASTIC_SURFACE_HLSLI

// BasicRenderer's stochastic.surface.v1: the primary surface and how light reflects from it, for the stochastic lighting module
// (Plugins/StochasticLighting). Included from StochasticShaders/include/stochasticCommon.hlsli (STOCHASTIC_USES_SURFACE), after
// StochasticHost/stochastic_lights.hlsli. The surface is rebuilt from the canonical surface textures exactly as the deferred pass builds
// it, and a light's contribution is the raster light loop's own (EvaluateDirectLightContribution).
//
//   StochasticHostSurface                                 FragmentInfo, LightingParameters and the base layer state
//   bool StochasticHostLoadSurface(uint2 pixel, float3 positionVS, float3 positionWS, float3 viewDirWS, out surface)
//   float3 StochasticHostSurfaceNormal(surface)           the shading normal (world space, unit)
//   void StochasticHostSurfaceAlbedo(surface, out float3 diffuse, out float3 specular)   equal to the DiffuseAlbedo and
//                                                         SpecularAlbedo inputs (BaseColorOpacity.rgb, SpecularAo.rgb)
//   StochasticHostSurface StochasticHostSurfaceWithNormal(surface, float3 normal)
//   bool StochasticHostEvaluateLight(surface, light, out float3 diffuse, out float3 specular)   unshadowed; false out of range
//   bool StochasticHostLightImportance(surface, light, out float value)   selection's cheap stand-in; false where it is 0
//   StochasticHostGuideContext, StochasticHostMakeGuideContext(surface)   the guide's per-pixel BRDF terms
//   bool StochasticHostGuideFast(surface, bool farField)  whether the guide's fast term matches the full one here
//   bool StochasticHostEvaluateLightGuide(surface, context, light, bool fast, out diffuse, out specular, out float3 incident,
//       out float3 toLight)                               the guide's term, the light's incident radiance and direction
//   void StochasticHostEvaluateDirectionalGuide(surface, context, float3 toLight, float radiance, bool fast, out diffuse,
//       out specular)                                     the guide's term for light of luminance radiance from toLight
//
// The resources it reads are declared by BrStochastic's declareSurface (src/Integrations/Stochastic/BrStochastic.cpp).

#ifndef LIGHTING_NO_VIRTUAL_SHADOW_MAPS
#define LIGHTING_NO_VIRTUAL_SHADOW_MAPS 1
#endif

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "include/lighting.hlsli"
#include "StochasticHost/stochastic_lights.hlsli"

struct StochasticHostSurface
{
    FragmentInfo fragment;
    LightingParameters parameters;
    OpenPBRBaseLayerState baseState;
    float3 position;
};

bool StochasticHostLoadSurface(uint2 pixel, float3 positionVS, float3 positionWS, float3 viewDirWS, out StochasticHostSurface surface)
{
    surface = (StochasticHostSurface)0;
    GetFragmentInfoCanonicalSurface(pixel, viewDirWS, positionVS, positionWS, SCREEN_SPACE_AO_MODE_OFF, surface.fragment);
    surface.parameters = MakeLightingParameters(surface.fragment);
    surface.baseState = MakeOpenPBRBaseLayerStateForLighting(surface.parameters);
    surface.position = positionWS;
    return true;
}

float3 StochasticHostSurfaceNormal(StochasticHostSurface surface)
{
    return surface.parameters.normal;
}

// GetFragmentInfoCanonicalSurface's diffuseColor and F0 are exactly BaseColorOpacity.rgb and SpecularAo.rgb at the pixel.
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
    result.parameters = MakeLightingParameters(result.fragment);
    result.baseState = MakeOpenPBRBaseLayerStateForLighting(result.parameters);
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
    const DirectLightContribution contribution = EvaluateDirectLightContribution(data, surface.parameters, surface.baseState);
    diffuse = contribution.diffuse;
    specular = contribution.specular;
    return true;
}

// Lambert diffuse plus a GGX distribution term for specular (no Fresnel or masking), times the unshadowed radiance: positive
// wherever the full contribution is (N.L and N.V both positive, in range).
bool StochasticHostLightImportance(StochasticHostSurface surface, LightInfo light, out float value)
{
    value = 0.0f;
    const LightFragmentData data = EvaluateLightAtPoint(light, surface.position);
    if (!LightInRange(light, data))
    {
        return false;
    }
    const float3 n = surface.parameters.normal;
    const float3 v = surface.parameters.viewDir;
    const float nl = dot(n, data.lightToFrag);
    const float nv = dot(n, v);
    if (nl <= 0.0f || nv <= 0.0f)
    {
        return false;
    }
    const float nh = saturate(dot(n, normalize(data.lightToFrag + v)));
    const float a2 = max(surface.parameters.specularAlpha * surface.parameters.specularAlpha, 1e-4f);
    const float denominator = nh * nh * (a2 - 1.0f) + 1.0f;
    const float distribution = a2 / (PI * denominator * denominator);
    const float diffuse = StochasticLuminance(surface.parameters.diffuseColor) * (1.0f / PI) * nl;
    const float specular = StochasticLuminance(surface.parameters.F0) * distribution / (4.0f * nv);
    value = StochasticLuminance(LightIncidentRadiance(data)) * (diffuse + specular);
    return true;
}

// ---- The guide's term (stochasticGuide.hlsl). Any deterministic positive term keeps the stationary mean; these are the knobs
// BasicRenderer's term takes.

// The guide's per-light term. 0: the full BRDF (EvaluateDirectLightContribution), exactly the estimator's contribution. 1: the
// cheap stand-in selection's importance uses (StochasticHostLightImportance): Lambert diffuse and a GGX distribution term for
// specular, no Fresnel, masking or energy terms, so in the denoiser's demodulated domain radiance * N.L / pi and radiance *
// D / (4 N.V). It keeps what makes the guide useful (the distance falloff, N.L, the lobe's shape and the normal map) and
// leaves out factors that change slowly with angle; any deterministic positive guide keeps the stationary mean (the ratio of
// sums is S / G times G). Returned as radiance times the floored albedos, so the demodulation at the end is unchanged.
// 2 (the default since 2026-11-17): the middle term (below), GGX D, masking and Schlick Fresnel with Lambert diffuse and its
// energy terms, falling back per pixel to the full BRDF where the material needs it (STOCHASTIC_GUIDE_MID_FALLBACK).
#ifndef STOCHASTIC_GUIDE_CHEAP_BRDF
#define STOCHASTIC_GUIDE_CHEAP_BRDF 2
#endif
// With 2: also the coat and fuzz layers, per light as the full BRDF evaluates them (1), or none (0).
#ifndef STOCHASTIC_GUIDE_MID_LAYERS
#define STOCHASTIC_GUIDE_MID_LAYERS 0
#endif
// With 2: the diffuse. 0: Lambert times the pixel's energy compensation. 1: also the light's half of it (the table, as the
// full BRDF). 2: the full base diffuse (EON with the light's table), so only the specular is approximated.
#ifndef STOCHASTIC_GUIDE_MID_DIFFUSE
#define STOCHASTIC_GUIDE_MID_DIFFUSE 1
#endif
// With 2: a pixel whose material has anything the middle term leaves out (coat, fuzz, glint, metal, diffuse roughness) takes
// the full BRDF instead, a choice per pixel, so the guide is the exact one everywhere (to EON's 1e-4 floor at zero diffuse
// roughness, with STOCHASTIC_GUIDE_MID_DIFFUSE 1 and STOCHASTIC_GUIDE_MID_LAYERS 0).
#ifndef STOCHASTIC_GUIDE_MID_FALLBACK
#define STOCHASTIC_GUIDE_MID_FALLBACK 1
#endif
bool StochasticBrGuideMidMatchesFull(StochasticHostSurface surface)
{
    bool simple = surface.parameters.coatWeight <= 0.0f && surface.parameters.fuzzWeight <= 0.0f && surface.parameters.glintEnabled == 0u;
#if !defined(CLOD_FORWARD_METAL) || CLOD_FORWARD_METAL
    simple = simple && surface.baseState.metalSpecularWeight <= 0.0f;
#endif
#if STOCHASTIC_GUIDE_MID_DIFFUSE < 2 && (!defined(CLOD_FORWARD_DIFFUSE_ROUGHNESS) || CLOD_FORWARD_DIFFUSE_ROUGHNESS)
    simple = simple && surface.baseState.baseDiffuseRoughness <= 0.0f;
#endif
    return simple;
}
// STOCHASTIC_GUIDE_PIXEL_BRDF 1: the full BRDF's per-view terms (the coat and fuzz states, five of the base layer's nine table
// samples and its analytic directional albedo) built once per pixel (MakeOpenPBRSurfaceBrdfFrame, the guide context), not per
// light. Exact (the same values).
#ifndef STOCHASTIC_GUIDE_PIXEL_BRDF
#define STOCHASTIC_GUIDE_PIXEL_BRDF 1
#endif
// The guide's exact walk with the middle term (STOCHASTIC_GUIDE_CHEAP_BRDF 2) and its per-pixel fallback: the choice is made once per
// pixel, outside the loop, so each loop is compiled for one term (inside the loop, both terms' registers at once: slower than
// the full BRDF alone). The far field's exact lights choose per light (STOCHASTIC_GUIDE_MID_FAR; 0: always the full BRDF).
#ifndef STOCHASTIC_GUIDE_MID_FAR
#define STOCHASTIC_GUIDE_MID_FAR 0
#endif

DirectLightContribution StochasticBrGuideContribution(LightFragmentData data, StochasticHostSurface surface, OpenPBRSurfaceBrdfFrame frame, bool mid)
{
#if STOCHASTIC_GUIDE_CHEAP_BRDF == 1
    // Never taken (no such flag): it keeps the full BRDF's resources (the OpenPBR tables) in the shader's interface, so
    // pso.recompile can switch between the two (a rebuild cannot change the resources a shader names).
    if ((STOCHASTIC_FLAGS & 0x80000000u) != 0u)
    {
        return EvaluateDirectLightContribution(data, surface.parameters, surface.baseState);
    }
    DirectLightContribution result = (DirectLightContribution)0;
    const float3 n = surface.parameters.normal;
    const float3 v = surface.parameters.viewDir;
    const float nl = dot(n, data.lightToFrag);
    const float nv = dot(n, v);
    if (nl <= 0.0f || nv <= 0.0f)
    {
        return result;
    }
    const float nh = saturate(dot(n, normalize(data.lightToFrag + v)));
    const float a2 = max(surface.parameters.specularAlpha * surface.parameters.specularAlpha, 1e-4f);
    const float denominator = nh * nh * (a2 - 1.0f) + 1.0f;
    const float distribution = a2 / (PI * denominator * denominator);
    const float3 radiance = max(LightIncidentRadiance(data), 0.0f);
    result.diffuse = radiance * (nl * (1.0f / PI)) * max(surface.fragment.diffuseColor, STOCHASTIC_DEMODULATION_FLOOR);
    result.specular = radiance * (distribution / (4.0f * nv)) * max(surface.fragment.F0, STOCHASTIC_DEMODULATION_FLOOR);
    result.total = result.diffuse + result.specular;
    return result;
#elif STOCHASTIC_GUIDE_CHEAP_BRDF == 2
    // The middle term (docs/stochastic_lighting.md "Speed options"): the base layer without the work that only
    // some materials need. Specular: one GGX D and correlated Smith masking shared by the dielectric and metal lobes, each
    // with its own Schlick Fresnel (the full BRDF's specularLobe), the dielectric's directional-albedo compensation and the
    // metal's multiple scattering from the per-pixel frame (the light's table complement taken as the average). Diffuse:
    // Lambert times both halves of the energy compensation (STOCHASTIC_GUIDE_MID_DIFFUSE). No coat, fuzz or glint
    // (STOCHASTIC_GUIDE_MID_LAYERS). With STOCHASTIC_GUIDE_MID_FALLBACK, mid is false for a pixel whose material has anything
    // left out and the full BRDF runs instead, so the guide is the exact one; without it, a never-taken branch keeps the full
    // BRDF's resources in the interface, as for 1.
#if STOCHASTIC_GUIDE_MID_FALLBACK
    if (!mid)
#else
    if ((STOCHASTIC_FLAGS & 0x80000000u) != 0u)
#endif
    {
        return EvaluateDirectLightContributionFrame(data, surface.parameters, surface.baseState, frame);
    }
    DirectLightContribution result = (DirectLightContribution)0;
    const float3 n = surface.parameters.normal;
    const float3 v = surface.parameters.viewDir;
    const float nl = saturate(dot(n, data.lightToFrag));
    const float nv = frame.baseView.NdotV;
    if (nl <= 0.0f || nv <= 0.0f)
    {
        return result;
    }
    const OpenPBRBaseLayerState state = surface.baseState;
    const float3 h = normalize(data.lightToFrag + v);
    const float nh = saturate(dot(n, h));
    const float lh = saturate(dot(data.lightToFrag, h));
    const float dv = D_GGX(state.specularAlpha, nh, h) * V_SmithGGXCorrelated(state.specularAlpha, nv, nl);
    float3 specular = state.dielectricSpecularWeight * fresnel(state.dielectricSpecularF0, lh) * frame.baseView.dielectricEnergyCompensation;
#if !defined(CLOD_FORWARD_METAL) || CLOD_FORWARD_METAL
    specular += state.metalSpecularWeight * fresnel(state.metalSpecularF0, lh);
    specular *= dv;
    specular += state.metalSpecularWeight * state.metalMultipleScatterScale * (min(frame.baseView.metalViewComplement, rcp(max(nl, 1.0e-4f))) / PI);
#else
    specular *= dv;
#endif
#if STOCHASTIC_GUIDE_MID_DIFFUSE == 0
    float3 diffuse = state.diffuseColor * (frame.baseView.diffuseViewCompensation / PI);
#else
    // The light's half of the diffuse energy compensation (one table, two samples), as the full BRDF has it.
    const float lightComplement = OpenPBRLookUpOpaqueDielectricEnergyComplement(state.weightedSpecularIor, state.specularAlpha, nl);
    const float diffuseEnergy = max(0.0f, frame.baseView.diffuseViewCompensation * lightComplement);
#if STOCHASTIC_GUIDE_MID_DIFFUSE == 2 && (!defined(CLOD_FORWARD_DIFFUSE_ROUGHNESS) || CLOD_FORWARD_DIFFUSE_ROUGHNESS)
    float3 diffuse = OpenPBRDiffuseEON(state.diffuseColor, state.baseDiffuseRoughness, nv, nl, dot(v, data.lightToFrag)) * diffuseEnergy;
#else
    float3 diffuse = state.diffuseColor * (diffuseEnergy / PI);
#endif
#endif
#if STOCHASTIC_GUIDE_MID_LAYERS
    // The coat and fuzz layers as the full BRDF has them (EvaluateOpenPBRSurfaceBrdfFrame): both attenuate the base, and
    // each adds its own lobe; each returns at once for a surface without it.
    const LightingParameters p = surface.parameters;
#if !defined(CLOD_FORWARD_COAT) || CLOD_FORWARD_COAT
    const OpenPBRCoatLayerState coatState = MakeOpenPBRCoatLayerState(state, p.coatColor, p.coatWeight, p.coatIor, p.coatRoughness, p.coatDarkening);
    float3 baseScale = OpenPBRCoatBaseLayerScaleComplete(coatState, nv, nl);
    float3 coatFr = 0.0f;
    if (coatState.presence > 0.0f)
    {
        coatFr = specularLobe(p.coatRoughness, p.coatF0, h, nv, nl, nh, lh)
            * (mx_ggx_energy_compensation(nv, p.coatRoughness, p.coatF0) * coatState.presence);
    }
#else
    float3 baseScale = 1.0f;
    const float3 coatFr = 0.0f;
#endif
#if !defined(CLOD_FORWARD_FUZZ) || CLOD_FORWARD_FUZZ
    const OpenPBRFuzzLayerState fuzzState = MakeOpenPBRFuzzLayerState(n, v, p.fuzzColor, p.fuzzWeight, p.fuzzRoughness);
    const float fuzzScale = OpenPBRFuzzBaseLayerScaleComplete(fuzzState, data.lightToFrag);
    const float3 fuzzFr = OpenPBRFuzzSheenBRDF(fuzzState, data.lightToFrag);
#else
    const float fuzzScale = 1.0f;
    const float3 fuzzFr = 0.0f;
#endif
    baseScale *= fuzzScale;
    diffuse *= baseScale;
    specular = specular * baseScale + coatFr * fuzzScale + fuzzFr;
#endif
    const float3 irradiance = LightIncidentRadiance(data) * nl;
    result.diffuse = diffuse * irradiance;
    result.specular = specular * irradiance;
    result.total = result.diffuse + result.specular;
    return result;
#elif STOCHASTIC_GUIDE_PIXEL_BRDF
    return EvaluateDirectLightContributionFrame(data, surface.parameters, surface.baseState, frame);
#else
    return EvaluateDirectLightContribution(data, surface.parameters, surface.baseState);
#endif
}

#define StochasticHostGuideContext OpenPBRSurfaceBrdfFrame

OpenPBRSurfaceBrdfFrame StochasticHostMakeGuideContext(StochasticHostSurface surface)
{
    return MakeOpenPBRSurfaceBrdfFrame(surface.parameters, surface.baseState);
}

// The middle term with its per-pixel fallback: fast where it matches the full BRDF. The far field's exact lights take it only
// with STOCHASTIC_GUIDE_MID_FAR.
bool StochasticHostGuideFast(StochasticHostSurface surface, bool farField)
{
#if STOCHASTIC_GUIDE_CHEAP_BRDF == 2 && STOCHASTIC_GUIDE_MID_FALLBACK
    return (!farField || STOCHASTIC_GUIDE_MID_FAR != 0) && StochasticBrGuideMidMatchesFull(surface);
#else
    return true;
#endif
}

bool StochasticHostEvaluateLightGuide(StochasticHostSurface surface, OpenPBRSurfaceBrdfFrame context, LightInfo light, bool fast,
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
    const DirectLightContribution contribution = StochasticBrGuideContribution(data, surface, context, fast);
    diffuse = contribution.diffuse;
    specular = contribution.specular;
    incident = LightIncidentRadiance(data);
    toLight = data.lightToFrag;
    return true;
}

void StochasticHostEvaluateDirectionalGuide(StochasticHostSurface surface, OpenPBRSurfaceBrdfFrame context, float3 toLight, float radiance,
    bool fast, out float3 diffuse, out float3 specular)
{
    LightFragmentData data = (LightFragmentData)0;
    data.lightType = LIGHT_TYPE_DIRECTIONAL;
    data.lightColor = 1.0f;
    data.intensity = radiance;
    data.lightToFrag = toLight;
    data.attenuation = 1.0f;
    data.spotAttenuation = 1.0f;
    const DirectLightContribution contribution = StochasticBrGuideContribution(data, surface, context, fast);
    diffuse = contribution.diffuse;
    specular = contribution.specular;
}

#endif // HOST_STOCHASTIC_SURFACE_HLSLI
