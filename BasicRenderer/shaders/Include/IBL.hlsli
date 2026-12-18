#ifndef __IBL_HLSLI__
#define __IBL_HLSLI__

#include "include/constants.hlsli"
#include "include/cbuffers.hlsli"
#include "include/PBR.hlsli"

// Irradiance at a surface facing n, from the environment's order-2 spherical harmonics (EnvironmentSH, written by
// sphericalHarmonics.hlsl already convolved with the clamped cosine and multiplied by the basis constants). Multiply by
// Fd_Lambert for the radiance a Lambertian surface reflects. Zero until the environment's coefficients are written.
float3 irradianceSH(float3 n, in const uint environmentIndex)
{
    StructuredBuffer<EnvironmentSH> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::IrradianceSHBuffer)];
    const EnvironmentSH sh = environments[environmentIndex];
    return sh.coefficients[0].rgb
        + sh.coefficients[1].rgb * n.y
        + sh.coefficients[2].rgb * n.z
        + sh.coefficients[3].rgb * n.x
        + sh.coefficients[4].rgb * (n.x * n.y)
        + sh.coefficients[5].rgb * (n.y * n.z)
        + sh.coefficients[6].rgb * (3.0f * n.z * n.z - 1.0f)
        + sh.coefficients[7].rgb * (n.x * n.z)
        + sh.coefficients[8].rgb * (n.x * n.x - n.y * n.y);
}

/**
 * Returns a color ambient occlusion based on a pre-computed visibility term.
 * The albedo term is meant to be the diffuse color or f0 for the diffuse and
 * specular terms respectively.
 */
float3 gtaoMultiBounce(float visibility, const float3 albedo)
{
    // Jimenez et al. 2016, "Practical Realtime Strategies for Accurate Indirect Occlusion"
    float3 a = 2.0404 * albedo - 0.3324;
    float3 b = -4.7951 * albedo + 0.6417;
    float3 c = 2.7552 * albedo + 0.6903;

    return max(float3(visibility.xxx), ((visibility * a + b) * visibility + c) * visibility);
}

void multiBounceAO(float visibility, const float3 albedo, inout float3 color)
{
//#if MULTI_BOUNCE_AMBIENT_OCCLUSION == 1 // Why would we not want this?
    color *= gtaoMultiBounce(visibility, albedo);
//#endif
}

void multiBounceSpecularAO(float visibility, const float3 albedo, inout float3 color)
{
//#if MULTI_BOUNCE_AMBIENT_OCCLUSION == 1 && SPECULAR_AMBIENT_OCCLUSION != SPECULAR_AO_OFF
    color *= gtaoMultiBounce(visibility, albedo);
//#endif
}

float SpecularAO_Lagarde(float NoV, float visibility, float roughness)
{
    // Lagarde and de Rousiers 2014, "Moving Frostbite to PBR"
    return saturate(pow(NoV + visibility, exp2(-16.0 * roughness - 1.0)) - 1.0 + visibility);
}

/*
Computes a specular occlusion term from the ambient occlusion term.
 */
float computeSpecularAO(float NdotV, float visibility, float roughness)
{
#if SPECULAR_AMBIENT_OCCLUSION == SPECULAR_AO_SIMPLE
    return SpecularAO_Lagarde(NdotV, visibility, roughness);
#elif SPECULAR_AMBIENT_OCCLUSION == SPECULAR_AO_BENT_NORMALS
    return SpecularAO_Cones(materialSurface, visibility, roughness);
#else
    return 1.0;
#endif
}

float3 getSpecularDominantDirection(const float3 n, const float3 r, float roughness)
{
    return lerp(r, n, roughness * roughness);
}

float3 getReflectedVector(float3 r, const float3 n, float roughness)
{
    // Anisotropy will change R
    return getSpecularDominantDirection(n, r, roughness);
}

float3 prefilteredRadiance(float3 reflection, float roughness, unsigned int prefilteredEnvironmentDescriptorIndex)
{
    
    TextureCube<float4> prefilteredEnvironment = ResourceDescriptorHeap[prefilteredEnvironmentDescriptorIndex];
    float lod = roughness * float(12 - 1);
    float4 specularSample = prefilteredEnvironment.SampleLevel(g_linearClamp, reflection, lod);
    return specularSample.rgb;
}

#define IBL_ANISOTROPIC_TAPS 4

// The prefiltered environment over an anisotropic GGX lobe (OP10.1): Cocco, Zanni and Chermain, "Anisotropic Specular
// Image-Based Lighting Based on BRDF Major Axis Sampling", CGF 43(7), 2024, ported from the authors' shader (AnisotropyEditor
// src/Render/Shaders/fast.frag, MIT). The lobe's slope-space confidence ellipse (radii alpha / sqrt 2 along t and b) gives,
// analytically, the half vectors at its major axis' ends and its minor axis' width; IBL_ANISOTROPIC_TAPS reflections spaced along
// the major axis read the existing prefiltered probe at a roughness from the minor width and the taps' spacing. The authors map
// that width to a mip by sqrt; here it becomes the probe's perceptual roughness, scaled so an isotropic lobe at normal
// incidence reads its own roughness. t, b, n: the lobe's turned frame; v the view (world); alphas along t and b.
// W171 (OP10.3): against IBL_ANISOTROPIC_REFERENCE (below), the four taps lose 0.5-1.4% of the gltf-extensions anisotropy
// spheres' luminance under the sky at strengths 1/3 to 1, so raster's sweep there turns the other way from path tracing's.
float3 prefilteredRadianceAnisotropic(float3 t, float3 b, float3 n, float3 v, float2 alphas, unsigned int prefilteredEnvironmentDescriptorIndex)
{
    const float3 wo = float3(dot(v, t), dot(v, b), dot(v, n));
#ifdef IBL_ANISOTROPIC_REFERENCE
    // A brute-force reference for the taps (W171), off by default: 1024 stratified samples of the lobe's visible normals
    // (Heitz 2018), each a lookup of the probe's roughness-1/11 mip, weighted by G1(l) (the lobe's l-density over the VNDF's
    // h-density; F is left to the albedo, as the split sum leaves it). Define it for every lighting shader, then preprocess.
    {
        float3 acc = 0.0f.xxx;
        float wsum = 0.0f;
        const float3 vh = normalize(float3(alphas.x * wo.x, alphas.y * wo.y, max(wo.z, 1.0e-4f)));
        const float lensq = vh.x * vh.x + vh.y * vh.y;
        const float3 T1 = lensq > 0.0f ? float3(-vh.y, vh.x, 0.0f) * rsqrt(lensq) : float3(1.0f, 0.0f, 0.0f);
        const float3 T2 = cross(vh, T1);
        [loop]
        for (uint i = 0; i < 1024u; ++i)
        {
            const float u1 = (float(i) + 0.5f) / 1024.0f;
            const float u2 = float(reversebits(i)) * 2.3283064365386963e-10f;
            const float r = sqrt(u1);
            const float phi = 2.0f * PI * u2;
            const float p1 = r * cos(phi);
            float p2 = r * sin(phi);
            const float s = 0.5f * (1.0f + vh.z);
            p2 = (1.0f - s) * sqrt(max(1.0f - p1 * p1, 0.0f)) + s * p2;
            const float3 nh = p1 * T1 + p2 * T2 + sqrt(max(0.0f, 1.0f - p1 * p1 - p2 * p2)) * vh;
            const float3 h = normalize(float3(alphas.x * nh.x, alphas.y * nh.y, max(0.0f, nh.z)));
            const float3 wi = reflect(-wo, h);
            if (wi.z <= 0.0f)
            {
                continue;
            }
            const float z2 = wi.z * wi.z;
            const float lam = 0.5f * (-1.0f + sqrt(1.0f + (alphas.x * alphas.x * wi.x * wi.x + alphas.y * alphas.y * wi.y * wi.y) / z2));
            const float w = 1.0f / (1.0f + lam);
            acc += w * prefilteredRadiance(normalize(t * wi.x + b * wi.y + n * wi.z), 1.0f / 11.0f, prefilteredEnvironmentDescriptorIndex);
            wsum += w;
        }
        return wsum > 0.0f ? acc / wsum : 0.0f.xxx;
    }
#endif
    const float2 elp = max(alphas, 1.0e-4f) * 0.70710678f;
    // The major axis' angle on the ellipse: the roots of the distance to the reflection's centre.
    const float r2x = elp.x * elp.x;
    const float r2y = elp.y * elp.y;
    const float2 wo2 = wo.xy * wo.xy;
    const float p0 = 2.0f * wo.x * wo.y * elp.x * elp.y;
    const float p1 = wo2.x * (r2x * r2y + r2y) - wo2.y * (r2x * r2y + r2x) + r2x - r2y;
    const float p2 = -p0 * (r2y + 1.0f);
    const float p3 = p0 * p2 * (r2x + 1.0f);
    const float disc = sqrt(max(p1 * p1 - p3, 0.0f));
    const float root0 = p2 == 0.0f ? step(0.0f, p1) * (PI / 2.0f) : atan((p1 + disc) / p2);
    const float root1 = p2 == 0.0f ? root0 + PI / 2.0f : atan((p1 - disc) / p2);
    const float2 a0 = elp * float2(cos(root1), sin(root1));
    float3 wm0 = normalize(float3(-a0, 1.0f));
    float3 wm1 = normalize(float3(a0, 1.0f));
    // Keep the taps' reflections above the horizon.
    {
        const float q0 = wm1.x * wo.x + wm1.y * wo.y;
        const float q1 = max(wo.z * (1.0f - wm1.z * wm1.z), 1.0e-8f);
        const float q2 = sqrt(max(q0 * q0 + wo.z * q1, 0.0f));
        const float t0 = max(0.5f + wm1.z * (q0 - q2) / (2.0f * q1), 0.0f);
        const float t1 = min(0.5f + wm1.z * (q0 + q2) / (2.0f * q1), 1.0f);
        const float3 first = wm0;
        wm0 = normalize(lerp(wm0, wm1, t0));
        wm1 = normalize(lerp(first, wm1, t1));
        const float angleDelta = (t0 > 0.0f ? t0 : t1 - 1.0f) * (root0 - root1);
        const float min0t = root0 + angleDelta;
        const float min1t = root0 - angleDelta + PI;
        const float3 min0Normal = normalize(float3(-elp * float2(cos(min0t), sin(min0t)), 1.0f));
        const float3 min1Normal = normalize(float3(-elp * float2(cos(min1t), sin(min1t)), 1.0f));
        const float minLength = length(reflect(-wo, min0Normal) - reflect(-wo, min1Normal));
        const float maxLength = max(length(reflect(-wo, wm0) - reflect(-wo, wm1)), 1.0e-6f);
        // Shift the major axis' ends inward by the minor width, which the probe's filter covers.
        const float ratio = saturate((maxLength - minLength) / maxLength);
        const float3 wc = normalize(wm0 + wm1);
        wm0 = normalize(wc + ratio * (wm0 - wc));
        wm1 = normalize(wc + ratio * (wm1 - wc));
        const float sampleWidth = 0.5f * max(minLength, 2.3f * maxLength / float(IBL_ANISOTROPIC_TAPS));
        const float roughness = saturate(sqrt(sampleWidth * 0.70710678f));
        float3 sum = 0.0f.xxx;
        [unroll]
        for (uint k = 0; k < IBL_ANISOTROPIC_TAPS; ++k)
        {
            const float3 wm = normalize(lerp(wm0, wm1, float(k) / float(IBL_ANISOTROPIC_TAPS - 1)));
            const float3 wi = reflect(-wo, wm);
            sum += prefilteredRadiance(normalize(t * wi.x + b * wi.y + n * wi.z), roughness, prefilteredEnvironmentDescriptorIndex);
        }
        return sum * (1.0f / float(IBL_ANISOTROPIC_TAPS));
    }
}

#endif // __IBL_HLSLI__
