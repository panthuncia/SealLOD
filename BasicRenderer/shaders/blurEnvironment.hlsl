#include "include/constants.hlsli"
#include "include/structs.hlsli"
#include "include/environmentBright.hlsli"

cbuffer PrefilterPC : register(b0, space0)
{
    uint SrcCubeSrvIndex;
    uint DstCubeUavIndex;
    uint Face;
    uint Size;
    uint RoughnessBits; // asuint(roughness)
    uint SampleCount;   // GGX samples per texel (EnvironmentFilterPass::PrefilterSampleCount)
    uint EnvironmentSHSrvIndex;
    uint EnvironmentIndex;
};

SamplerState gLinearClamp : register(s0);

// Face uv [-1,1] -> world dir
float3 FaceUVToDir(uint face, float2 uv)
{
    switch (face)
    {
        case 0:
            return normalize(float3(1.0, uv.y, -uv.x)); // +X
        case 1:
            return normalize(float3(-1.0, uv.y, uv.x)); // -X
        case 2:
            return normalize(float3(uv.x, 1.0, -uv.y)); // +Y
        case 3:
            return normalize(float3(uv.x, -1.0, uv.y)); // -Y
        case 4:
            return normalize(float3(uv.x, uv.y, 1.0)); // +Z
        default:
            return normalize(float3(-uv.x, uv.y, -1.0)); // -Z
    }
}

float3 ImportanceSampleGGX(float2 Xi, float3 N, float roughness)
{
    float a = roughness * roughness;

    float phi = 2.0 * PI * Xi.x;
    float cosTheta = sqrt((1.0 - Xi.y) / (1.0 + (a * a - 1.0) * Xi.y));
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));

    float3 H;
    H.x = cos(phi) * sinTheta;
    H.y = sin(phi) * sinTheta;
    H.z = cosTheta;

    float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);

    float3 sampleVec = tangent * H.x + bitangent * H.y + N * H.z;
    return normalize(sampleVec);
}

uint ReverseBits(uint bits)
{
    bits = (bits << 16) | (bits >> 16);
    bits = ((bits & 0x55555555u) << 1) | ((bits & 0xAAAAAAAAu) >> 1);
    bits = ((bits & 0x33333333u) << 2) | ((bits & 0xCCCCCCCCu) >> 2);
    bits = ((bits & 0x0F0F0F0Fu) << 4) | ((bits & 0xF0F0F0F0u) >> 4);
    bits = ((bits & 0x00FF00FFu) << 8) | ((bits & 0xFF00FF00u) >> 8);
    return bits;
}

float RadicalInverse_VdC(uint bits)
{
    return float(ReverseBits(bits)) * 2.3283064365386963e-10;
}

float2 Hammersley(uint i, uint N)
{
    return float2(float(i) / float(N), RadicalInverse_VdC(i));
}

// A sun disc is a few hundredths of a percent of the sphere with half of its light (sky.hdr). GGX samples either hit it or miss it,
// at the same places of the lobe in every texel, so it came out as a cloud of its copies (D190). It is added apart instead: every
// texel of the group weighs the same points of the disc, one per cell of the cone's polar grid, by its own lobe.
#define BRIGHT_POINTS (ENVIRONMENT_BRIGHT_GRID * ENVIRONMENT_BRIGHT_GRID)
#define GROUP_THREADS 64u
groupshared float3 g_brightDirection[BRIGHT_POINTS];
groupshared float3 g_brightLight[BRIGHT_POINTS]; // excess radiance times solid angle

float3 BrightExcess(float3 radiance)
{
    const float luminance = dot(radiance, float3(0.2126f, 0.7152f, 0.0722f));
    return luminance > ENVIRONMENT_BRIGHT_LUMINANCE ? radiance * (1.0f - ENVIRONMENT_BRIGHT_LUMINANCE / luminance) : 0.0f.xxx;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID, uint thread : SV_GroupIndex)
{
    const float roughness = asfloat(RoughnessBits);
    StructuredBuffer<EnvironmentSH> environments = ResourceDescriptorHeap[EnvironmentSHSrvIndex];
    const float4 brightCone = environments[EnvironmentIndex].brightCone;
    // Zero when the environment has no such disc, or its harmonics are not written yet: the samples below then take it all.
    // A mirror mip copies its texel.
    const float3 brightIrradiance = environments[EnvironmentIndex].brightIrradiance.rgb;
    const bool brightApart = roughness > 0.0f && any(brightIrradiance > 0.0f);
    if (brightApart) {
        TextureCube<float4> source = ResourceDescriptorHeap[SrcCubeSrvIndex];
        for (uint cell = thread; cell < BRIGHT_POINTS; cell += GROUP_THREADS) {
            const float3 direction = EnvironmentBrightCellDirection(brightCone, cell, 0.5f.xx);
            g_brightDirection[cell] = direction;
            g_brightLight[cell] = BrightExcess(source.SampleLevel(gLinearClamp, direction, 0.0f).rgb) *
                (EnvironmentBrightCellFraction(cell) * 2.0f * PI * brightCone.w);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (tid.x >= Size || tid.y >= Size)
        return;

    // Compute cube face direction for this pixel
    float2 uv = (float2(tid.xy) + 0.5) / float(Size); // [0,1]
    uv = uv * 2.0 - 1.0; // [-1,1]
    uv.y = -uv.y; // Invert for DirectX
    float3 N = normalize(FaceUVToDir(Face, uv));
    float3 V = N;

    TextureCube<float4> srcCube = ResourceDescriptorHeap[SrcCubeSrvIndex];
    RWTexture2D<float4> dstCube = ResourceDescriptorHeap[DstCubeUavIndex];

    // The output is HDR (RGBA16F, OP9.5d): an environment's sun is a small, very bright region (sky.hdr: half its energy in
    // 0.07% of its texels), and too few samples per texel leave it as blotches in the rough mips. The pass scales the count
    // with the lobe (a fixed budget per face: few texels in a rough mip, many samples each).
    const uint SAMPLE_COUNT = max(SampleCount, 1u);
    float3 prefiltered = 0.0;
    float totalWeight = 0.0;

    [loop]
    for (uint i = 0; i < SAMPLE_COUNT; ++i)
    {
        float2 Xi = Hammersley(i, SAMPLE_COUNT);
        float3 H = ImportanceSampleGGX(Xi, N, roughness);
        float3 L = normalize(2.0 * dot(V, H) * H - V);
        float ndotl = max(dot(N, L), 0.0);

        if (ndotl > 0.0)
        {
            float3 c = srcCube.SampleLevel(gLinearClamp, L, 0.0f).rgb;
            if (brightApart) c -= BrightExcess(c);
            prefiltered += c * ndotl;
            totalWeight += ndotl;
        }
    }

    if (brightApart) {
        // The samples' density with V = N is D(h) / 4, so the disc adds the integral of L D / 4 NoL times their count.
        const float a2 = roughness * roughness * roughness * roughness;
        float3 lobe = 0.0f.xxx;
        float3 points = 0.0f.xxx;
        [loop]
        for (uint cell = 0u; cell < BRIGHT_POINTS; ++cell) {
            const float3 offset = N - g_brightDirection[cell];
            const float sin2H = 0.25f * dot(offset, offset); // 1 - NoH^2, exact for narrow lobes
            const float denominator = 1.0f - (1.0f - sin2H) * (1.0f - a2);
            const float density = a2 / (4.0f * PI * denominator * denominator);
            lobe += g_brightLight[cell] * (density * max(dot(N, g_brightDirection[cell]), 0.0f));
            points += g_brightLight[cell] * max(dot(brightCone.xyz, g_brightDirection[cell]), 0.0f);
        }
        // The points give the disc's shape; its light is the one summed over every texel.
        prefiltered += lobe * (brightIrradiance / max(points, 1e-20f)) * float(SAMPLE_COUNT);
    }
    prefiltered = (totalWeight > 0.0) ? prefiltered / totalWeight : 0.0;
    dstCube[tid.xy] = float4(prefiltered, 1.0);
}
