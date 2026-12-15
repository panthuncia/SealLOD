#ifndef TEST_KINDS_TEST_RIPPLE_HLSLI
#define TEST_KINDS_TEST_RIPPLE_HLSLI

// TEST_RIPPLE (SLAB_EXTENSION_KIND_TEST_RIPPLE, id 30): a test-only two-unit Distribution extension, S(h) = 1 + a cos(k phi_h).
// CPU twin: ../TestKinds.h TestRippleExtension. Payload p0 = (a, k); stored words: word 1 holds a, word 4 k (floats).

struct SlabExtensionTestRipple : ISlabDistributionExtension
{
    float Modulation(SlabSurfaceExtension e, float alpha, float3 h, SlabFrame frame)
    {
        if (h.z <= 0.0f)
        {
            return 0.0f;
        }
        return 1.0f + e.p0.x * cos(e.p0.y * atan2(h.y, h.x));
    }

    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        e.p0 = float4(asfloat(words0.y), asfloat(words1.x), 0.0f, 0.0f);
        return e;
    }

    // Encode: a clamped to [0, 1] (0.5 when absent), k rounded and clamped to [1, 16] (3 when absent).
    void Encode(float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)
    {
        const float a = clamp(count > 0u ? parameters0.x : 0.5f, 0.0f, 1.0f);
        const float k = floor(clamp(count > 1u ? parameters0.y : 3.0f, 1.0f, 16.0f) + 0.5f);
        words0 = uint4(0u, asuint(a), 0u, 0u);
        words1 = uint4(asuint(k), 0u, 0u, 0u);
    }
};

#endif // TEST_KINDS_TEST_RIPPLE_HLSLI
