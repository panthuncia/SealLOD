#ifndef SLAB_EXTENSION_ANISOTROPY_HLSLI
#define SLAB_EXTENSION_ANISOTROPY_HLSLI

// ANISOTROPY (SLAB_EXTENSION_KIND_ANISOTROPY, id 27): the materials module's Frame extension for KHR_materials_anisotropy (OP9.5b),
// registered by a host that wants it (materials::RegisterGltfExtensionKinds). Its frame's tangent is the stored world direction
// projected into the closure's tangent plane; its factor is the anisotropic GGX's D G2 (alpha_t = mix(alpha, 1, strength^2) along
// the tangent, alpha_b = alpha) over the isotropic one's. CPU twin: SlabCore SlabExtensionsGltf.cpp.
//
// Stored words: 1 asuint(strength), 2 the direction octahedral (two 16-bit snorms, x low); words 0 and 3 zero. Payload
// p0 = (strength, direction).

// The direction's octahedral code, as the CPU twin computes it in float (a zero direction is +z).
uint SlabAnisotropyEncodeDirection(float3 d)
{
    float l1 = abs(d.x) + abs(d.y) + abs(d.z);
    if (!(l1 > 1.0e-20f))
    {
        d = float3(0.0f, 0.0f, 1.0f);
        l1 = 1.0f;
    }
    float px = d.x / l1;
    float py = d.y / l1;
    if (d.z < 0.0f)
    {
        const float ox = (1.0f - abs(py)) * (px >= 0.0f ? 1.0f : -1.0f);
        const float oy = (1.0f - abs(px)) * (py >= 0.0f ? 1.0f : -1.0f);
        px = ox;
        py = oy;
    }
    const int qx = (int)floor(clamp(px, -1.0f, 1.0f) * 32767.0f + 0.5f);
    const int qy = (int)floor(clamp(py, -1.0f, 1.0f) * 32767.0f + 0.5f);
    return (asuint(qx) & 0xFFFFu) | ((asuint(qy) & 0xFFFFu) << 16);
}

float3 SlabAnisotropyDecodeDirection(uint word)
{
    float px = float(int(word << 16) >> 16) / 32767.0f;
    float py = float(int(word) >> 16) / 32767.0f;
    const float z = 1.0f - abs(px) - abs(py);
    if (z < 0.0f)
    {
        const float ox = (1.0f - abs(py)) * (px >= 0.0f ? 1.0f : -1.0f);
        const float oy = (1.0f - abs(px)) * (py >= 0.0f ? 1.0f : -1.0f);
        px = ox;
        py = oy;
    }
    return normalize(float3(px, py, z));
}

// (alpha_t, alpha_b) for an isotropic alpha and a KHR anisotropy strength (SlabCore AnisotropicAlphas).
float2 SlabAnisotropicAlphas(float alpha, float anisotropy)
{
    const float a = saturate(anisotropy);
    const float ab = clamp(alpha, 1.0e-3f, 1.0f);
    return float2(ab + (1.0f - ab) * a * a, ab);
}

float SlabAnisotropicLambda(float2 alphas, float3 w)
{
    const float z2 = max(w.z * w.z, 1.0e-12f);
    return 0.5f * (-1.0f + sqrt(1.0f + (alphas.x * alphas.x * w.x * w.x + alphas.y * alphas.y * w.y * w.y) / z2));
}

struct SlabExtensionAnisotropy : ISlabFrameExtension
{
    SlabFrame TangentFrame(SlabSurfaceExtension e, SlabFrame frame)
    {
        const float3 t = e.p0.yzw - frame.n * dot(frame.n, e.p0.yzw);
        const float l2 = dot(t, t);
        if (!(l2 > 1.0e-12f))
        {
            return frame; // the direction along the normal: no tangent
        }
        SlabFrame turned;
        turned.n = frame.n;
        turned.t = t * rsqrt(l2);
        turned.b = cross(turned.n, turned.t);
        return turned;
    }

    float FrameModulation(SlabSurfaceExtension e, float alpha, float3 l, float3 v)
    {
        const float anisotropy = saturate(e.p0.x);
        if (anisotropy <= 0.0f || l.z <= 0.0f || v.z <= 0.0f)
        {
            return 1.0f;
        }
        const float2 a = SlabAnisotropicAlphas(alpha, anisotropy);
        const float3 h = normalize(l + v);
        const float isotropic = SlabGgxD(alpha, h) / (1.0f + SlabSmithLambda(alpha, l.z) + SlabSmithLambda(alpha, v.z));
        if (!(isotropic > 1.0e-30f))
        {
            return 1.0f;
        }
        const float x = h.x / a.x;
        const float y = h.y / a.y;
        const float d = x * x + y * y + h.z * h.z;
        const float anisotropicD = 1.0f / (SLAB_PI * a.x * a.y * d * d);
        const float anisotropic = anisotropicD / (1.0f + SlabAnisotropicLambda(a, l) + SlabAnisotropicLambda(a, v));
        return anisotropic / isotropic;
    }

    float2 LobeAlphas(SlabSurfaceExtension e, float alpha)
    {
        return SlabAnisotropicAlphas(alpha, e.p0.x);
    }

    // The anisotropic lobe at `strength` baked into the roughness: alpha moves toward sqrt((alpha_t^2 + alpha_b^2) / 2).
    SlabSurfaceClosure Bake(SlabSurfaceExtension e, float strength, SlabSurfaceClosure c)
    {
        const float roughness = saturate(c.p0.w);
        const float alpha = roughness * roughness;
        const float2 a = SlabAnisotropicAlphas(alpha, e.p0.x);
        const float baked = sqrt(0.5f * dot(a, a));
        c.p0.w = sqrt(alpha + saturate(strength) * (baked - alpha));
        return c;
    }

    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        e.p0 = float4(asfloat(words0.y), SlabAnisotropyDecodeDirection(words0.z));
        return e;
    }

    // Encode: the strength (0 when absent) clamped to [0, 1], then the direction ((1, 0, 0) where absent) octahedral.
    void Encode(float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)
    {
        const float a = min(max(count > 0u ? parameters0.x : 0.0f, 0.0f), 1.0f);
        const float3 d = float3(count > 1u ? parameters0.y : 1.0f, count > 2u ? parameters0.z : 0.0f, count > 3u ? parameters0.w : 0.0f);
        words0 = uint4(0u, asuint(a), SlabAnisotropyEncodeDirection(d), 0u);
        words1 = uint4(0u, 0u, 0u, 0u);
    }
};

#endif // SLAB_EXTENSION_ANISOTROPY_HLSLI
