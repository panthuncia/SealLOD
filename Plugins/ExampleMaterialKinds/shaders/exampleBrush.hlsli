#ifndef EXAMPLE_KINDS_EXAMPLE_BRUSH_HLSLI
#define EXAMPLE_KINDS_EXAMPLE_BRUSH_HLSLI

// EXAMPLE_BRUSH (SLAB_EXTENSION_KIND_EXAMPLE_BRUSH, id 16): a one-unit Distribution extension registered from outside the materials
// module (OP8.1), S(h) = 1 + a cos(2 phi_h), phi_h the half vector's azimuth from the world direction d's projection into the
// closure's tangent plane; mean 1 under any isotropic D. CPU twin: include/ExampleMaterialKinds/ExampleKinds.h.
//
// Stored words: word 1 asuint(a), word 2 d octahedral (two 16-bit snorms, x low); words 0 and 3 zero. Payload p0 = (a, d).

#define EXAMPLE_BRUSH_MAX_AMPLITUDE 0.95f

// The direction's octahedral code, as the CPU twin computes it in float (a zero direction is +z).
uint ExampleBrushEncodeDirection(float3 d)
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

float3 ExampleBrushDecodeDirection(uint word)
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

struct SlabExtensionExampleBrush : ISlabDistributionExtension
{
    float Modulation(SlabSurfaceExtension e, float alpha, float3 h, SlabFrame frame)
    {
        if (h.z <= 0.0f)
        {
            return 0.0f;
        }
        const float3 d = SlabToLocal(frame, e.p0.yzw);
        const float tt = d.x * d.x + d.y * d.y;
        const float hh = h.x * h.x + h.y * h.y;
        if (tt < 1.0e-12f || hh < 1.0e-12f)
        {
            return 1.0f; // the direction along the normal, or h on it: no azimuth
        }
        // The amplitude fades out as the direction nears the normal (its projection below 1% of its length).
        const float c = h.x * d.x + h.y * d.y;
        return 1.0f + e.p0.x * min(tt * 1.0e4f, 1.0f) * (2.0f * c * c / (tt * hh) - 1.0f);
    }

    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        e.p0 = float4(asfloat(words0.y), ExampleBrushDecodeDirection(words0.z));
        return e;
    }

    // Encode: the amplitude clamped to [0, EXAMPLE_BRUSH_MAX_AMPLITUDE] (0.5 when absent), then the direction ((1, 0, 0) where
    // absent) octahedral.
    void Encode(float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)
    {
        const float a = clamp(count > 0u ? parameters0.x : 0.5f, 0.0f, EXAMPLE_BRUSH_MAX_AMPLITUDE);
        const float3 d = float3(count > 1u ? parameters0.y : 1.0f, count > 2u ? parameters0.z : 0.0f, count > 3u ? parameters0.w : 0.0f);
        words0 = uint4(0u, asuint(a), ExampleBrushEncodeDirection(d), 0u);
        words1 = uint4(0u, 0u, 0u, 0u);
    }
};

#endif // EXAMPLE_KINDS_EXAMPLE_BRUSH_HLSLI
