#ifndef __IBL_HLSLI__
#define __IBL_HLSLI__

#include "include/constants.hlsli"
#include "include/cbuffers.hlsli"
#include "include/environmentIrradiance.hlsli"
#include "include/PBR.hlsli"

// Irradiance at a surface facing n, from the environment (environmentIrradiance.hlsli). Multiply by Fd_Lambert for the radiance a
// Lambertian surface reflects. Zero until the environment's coefficients are written.
float3 irradianceSH(float3 n, in const uint environmentIndex)
{
    StructuredBuffer<EnvironmentSH> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::IrradianceSHBuffer)];
    return EnvironmentIrradiance(environments, environmentIndex, n);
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
    // The filter pass spreads roughness 0 to 1 over the cube's whole mip chain.
    uint width = 1u;
    uint height = 1u;
    uint mips = 1u;
    prefilteredEnvironment.GetDimensions(0u, width, height, mips);
    float lod = saturate(roughness) * float(mips - 1u);
    float4 specularSample = prefilteredEnvironment.SampleLevel(g_linearClamp, reflection, lod);
    return specularSample.rgb;
}

#define IBL_ANISOTROPIC_TAPS 4

// The prefiltered environment over an anisotropic GGX lobe: IBL_ANISOTROPIC_TAPS lookups placed as the lobe's visible normals
// are distributed. Dupuy and Benyoub ("Sampling Visible GGX Normals with Spherical Caps", 2023): in the space where the lobe is a
// hemisphere (h scaled by the alphas), a visible normal is s + c, s the stretched view and c uniform on the cap c.z > -s.z of the
// unit sphere. The sphere's area is uniform along any axis, so the cap is cut into slices across the major axis; a tap stands at
// the middle of its slice's arc and weighs the slice's visible share times G1(l), the masking a reflected direction keeps
// (IBL_ANISOTROPIC_REFERENCE's weight). Each reads the probe at a roughness from the minor width and the taps' spacing.
// The slices' positions and weights and the two width factors are fitted to the reference over views, alphas (roughness 0.2 to 0.7,
// strength 1/3 to 1) and rotations of the sky: a sphere's mean light is 6% off (rms), a pixel's error 0.9 of the mean radiance under
// a sun; Cocco 2024's four taps on the slope ellipse's major axis gave 20% and 1.3. Six fitted taps would give 5.5% and 0.8.
// t, b, n: the lobe's turned frame; v the view (world); alphas along t and b.
static const float2 IBL_ANISOTROPIC_SLICES[IBL_ANISOTROPIC_TAPS] = { // the slice's c along the major axis, its weight
    float2(-0.895f, 0.78f), float2(-0.372f, 1.0f), float2(0.372f, 1.0f), float2(0.895f, 0.78f)
};
#define IBL_ANISOTROPIC_MINOR_WIDTH 0.85f
#define IBL_ANISOTROPIC_SPACING_WIDTH 0.17f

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
    // The major axis first; the lobe is symmetric, so the swapped frame's handedness does not matter.
    const bool swapped = alphas.y > alphas.x;
    const float3 major = swapped ? b : t;
    const float3 minor = swapped ? t : b;
    const float3 view = float3(swapped ? wo.yx : wo.xy, wo.z);
    const float2 a = max(swapped ? alphas.yx : alphas.xy, 1.0e-4f);
    const float3 stretched = normalize(float3(a * view.xy, max(view.z, 1.0e-4f)));
    float3 directions[IBL_ANISOTROPIC_TAPS];
    float weights[IBL_ANISOTROPIC_TAPS];
    [unroll]
    for (uint k = 0; k < IBL_ANISOTROPIC_TAPS; ++k)
    {
        const float x = IBL_ANISOTROPIC_SLICES[k].x;
        const float radius = sqrt(1.0f - x * x);
        const float3 h = normalize(float3(a.x * (x + stretched.x), a.y * stretched.y, radius + stretched.z));
        const float3 l = reflect(-view, h);
        // The arc's visible share, linear in its limit (acos within 0.09 of the whole arc), times G1(l); 0 below the horizon.
        const float z = max(l.z, 0.0f);
        const float g1 = 2.0f * z / max(z + sqrt(z * z + dot(a * l.xy, a * l.xy)), 1.0e-6f);
        weights[k] = IBL_ANISOTROPIC_SLICES[k].y * (1.0f + min(stretched.z / radius, 1.0f)) * g1;
        directions[k] = l;
    }
    float3 sum = 0.0f.xxx;
    float weightSum = 0.0f;
    [unroll]
    for (uint k = 0; k < IBL_ANISOTROPIC_TAPS; ++k)
    {
        const uint before = k > 0u ? k - 1u : 0u;
        const uint after = min(k + 1u, IBL_ANISOTROPIC_TAPS - 1u);
        const float spacing = length(directions[after] - directions[before]) / float(after - before);
        const float2 width = float2(IBL_ANISOTROPIC_MINOR_WIDTH * a.y, IBL_ANISOTROPIC_SPACING_WIDTH * spacing);
        const float roughness = sqrt(saturate(length(width))); // the probe's perceptual roughness
        const float3 l = directions[k];
        sum += weights[k] * prefilteredRadiance(major * l.x + minor * l.y + n * l.z, roughness, prefilteredEnvironmentDescriptorIndex);
        weightSum += weights[k];
    }
    return sum / max(weightSum, 1.0e-6f);
}

#endif // __IBL_HLSLI__
