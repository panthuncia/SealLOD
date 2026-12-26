#ifndef SCREEN_SPACE_SUBSURFACE_HLSLI
#define SCREEN_SPACE_SUBSURFACE_HLSLI

// What deferred lighting's split (deferred.hlsl DeferredScreenSpaceSubsurface) and the screen-space subsurface pass
// (Lighting/screenSpaceSubsurface.hlsl; OP10.8) share: each SUBSURFACE pixel's profile as the split writes it, and the profile's
// slab transmittance. The profile is the multiple-scattering Burley profile of slabSubsurfaceHybrid.hlsli (OP10.7's, fitted to
// SlabCore's walk), not a fork of it.

// The profile's slab transmittance through thickness t (per channel, length d): the normalized diffusion R integrated over the
// plane a distance t away, the integral of R(sqrt(r^2 + t^2)) 2 pi r dr = (e^{-t/d} + 3 e^{-t/(3d)}) / 4 (Golubev 2018's
// thick-object transmission for Burley's profile).
float3 ScreenSpaceSubsurfaceTransmittance(float thickness, float3 d)
{
    const float3 dd = max(d, 1.0e-7f.xxx);
    return 0.25f * (exp(-thickness / dd) + 3.0f * exp(-thickness / (3.0f * dd)));
}

uint ScreenSpaceSubsurfacePackUnit(float3 v)
{
    // Octahedral, 16 bits per axis.
    v /= max(abs(v.x) + abs(v.y) + abs(v.z), 1.0e-20f);
    const float2 e = v.z >= 0.0f ? v.xy : (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
    const uint2 q = uint2(round(saturate(e * 0.5f + 0.5f) * 65535.0f));
    return q.x | (q.y << 16);
}

float3 ScreenSpaceSubsurfaceUnpackUnit(uint packed)
{
    const float2 e = float2(packed & 0xffffu, packed >> 16) / 65535.0f * 2.0f - 1.0f;
    float3 v = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (v.z < 0.0f) {
        v.xy = (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
    }
    return normalize(v);
}

// A pixel's profile: the energy the pass spreads (w x the profile's energy, per channel), the profile's lengths d (metres) and the
// shading normal. Halves for the first two (R32G32B32A32_UInt).
struct ScreenSpaceSubsurfaceProfile
{
    float3 energy;
    float3 d;
    float3 normal;
};

uint4 ScreenSpaceSubsurfacePack(float3 energy, float3 d, float3 normal)
{
    return uint4(f32tof16(energy.x) | (f32tof16(energy.y) << 16), f32tof16(energy.z) | (f32tof16(d.x) << 16),
        f32tof16(d.y) | (f32tof16(d.z) << 16), ScreenSpaceSubsurfacePackUnit(normal));
}

ScreenSpaceSubsurfaceProfile ScreenSpaceSubsurfaceUnpack(uint4 words)
{
    ScreenSpaceSubsurfaceProfile p;
    p.energy = float3(f16tof32(words.x), f16tof32(words.x >> 16), f16tof32(words.y));
    p.d = float3(f16tof32(words.y >> 16), f16tof32(words.z), f16tof32(words.z >> 16));
    p.normal = ScreenSpaceSubsurfaceUnpackUnit(words.w);
    return p;
}

// The w of a pixel's moments: the frame's taps (at most 64) and the low 16 bits of the frame index, a whole number a float holds
// exactly. The pass writes only subsurface pixels, so a texel can be older than last frame.
float ScreenSpaceSubsurfacePackTaps(uint taps, uint frameIndex)
{
    return float(taps + 256u * (frameIndex & 0xffffu));
}

float ScreenSpaceSubsurfaceTaps(float packed)
{
    return float(uint(packed) & 0xffu);
}

// Whether the texel is last frame's.
bool ScreenSpaceSubsurfaceIsLastFrame(float packed, uint frameIndex)
{
    return (uint(packed) >> 8) == ((frameIndex - 1u) & 0xffffu);
}

#endif // SCREEN_SPACE_SUBSURFACE_HLSLI
