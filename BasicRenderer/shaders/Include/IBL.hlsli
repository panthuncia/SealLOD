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

#endif // __IBL_HLSLI__
