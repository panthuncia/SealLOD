#ifndef __ENVIRONMENT_IRRADIANCE_HLSLI__
#define __ENVIRONMENT_IRRADIANCE_HLSLI__

#include "include/constants.hlsli"
#include "include/structs.hlsli"

// An environment's diffuse light (EnvironmentSH, written by sphericalHarmonics.hlsl): order-2 spherical harmonics, plus its
// bright part as one direction. Nine coefficients cannot hold a sun disc: in textures/environment/sky.hdr it carries half of the
// light, and harmonics of the whole image are 18% off on average and up to 57% at worst (-17.7% facing +z), against 1.3% and 5%
// with the disc apart.

// A bright part in a cone wider than this (1 - cos of 20 degrees) is not one direction, and stays in the harmonics.
#define ENVIRONMENT_BRIGHT_APART_MAX_CONE 0.0603f

// The basis constants squared (projection and reconstruction) times the convolution with the clamped cosine (A0 = pi,
// A1 = 2pi/3, A2 = pi/4, Ramamoorthi and Hanrahan 2001).
static const float kEnvironmentSHScale[9] = {
    PI * 0.282094792f * 0.282094792f,
    (2.0f * PI / 3.0f) * 0.488602512f * 0.488602512f,
    (2.0f * PI / 3.0f) * 0.488602512f * 0.488602512f,
    (2.0f * PI / 3.0f) * 0.488602512f * 0.488602512f,
    (PI / 4.0f) * 1.092548431f * 1.092548431f,
    (PI / 4.0f) * 1.092548431f * 1.092548431f,
    (PI / 4.0f) * 0.315391565f * 0.315391565f,
    (PI / 4.0f) * 1.092548431f * 1.092548431f,
    (PI / 4.0f) * 0.546274215f * 0.546274215f,
};

// The basis without its constants.
float EnvironmentSHBasis(uint index, float3 d)
{
    switch (index) {
        case 0: return 1.0f;
        case 1: return d.y;
        case 2: return d.z;
        case 3: return d.x;
        case 4: return d.x * d.y;
        case 5: return d.y * d.z;
        case 6: return 3.0f * d.z * d.z - 1.0f;
        case 7: return d.x * d.z;
        default: return d.x * d.x - d.y * d.y;
    }
}

// The irradiance of a surface facing n.
float3 EnvironmentIrradiance(StructuredBuffer<EnvironmentSH> environments, uint environmentIndex, float3 n)
{
    float3 irradiance = environments[environmentIndex].brightIrradiance.rgb * max(dot(n, environments[environmentIndex].brightCone.xyz), 0.0f);
    [unroll] for (uint i = 0u; i < 9u; ++i)
        irradiance += environments[environmentIndex].coefficients[i].rgb * EnvironmentSHBasis(i, n);
    return irradiance;
}

// Coefficient i with the bright part folded back in, for a reader that only takes harmonics.
float3 EnvironmentSHCoefficientWithBright(StructuredBuffer<EnvironmentSH> environments, uint environmentIndex, uint i)
{
    return environments[environmentIndex].coefficients[i].rgb + environments[environmentIndex].brightIrradiance.rgb *
        (kEnvironmentSHScale[i] * EnvironmentSHBasis(i, environments[environmentIndex].brightCone.xyz));
}

#endif // __ENVIRONMENT_IRRADIANCE_HLSLI__
