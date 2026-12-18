#ifndef SLAB_EXTENSION_DIFFUSE_TRANSMISSION_HLSLI
#define SLAB_EXTENSION_DIFFUSE_TRANSMISSION_HLSLI

// DIFFUSE_TRANSMISSION (SLAB_EXTENSION_KIND_DIFFUSE_TRANSMISSION, id 30): the materials module's built-in thin-walled diffuse
// transmission (OP10.5), an Interior extension registered for every host with INTERIOR. A thin sheet that scatters diffusely
// (OpenPBR §7's thin-walled subsurface, KHR_materials_diffuse_transmission): weight t of its closure's diffuse crosses the surface
// instead of reflecting, with colour c. The surface folds it into its Slab closure (surfaceLighting.hlsli MaterialsLightingPrepare,
// slabSurface.hlsli SlabSurfaceResolveCovers): the diffuse albedo times 1 - t, a Lambertian transmission lobe of albedo t c
// (slabClosureSlab.hlsli). Its interior is thin-walled with no medium. CPU twin: SlabCore SlabExtensionsGltf.cpp
// (DiffuseTransmissionExtensionModel).
//
// Stored words: 1 the weight as a unorm16 (bits 0-15), 2 the colour as three 10-bit unorms, red low. Payload p0 = (colour, weight).

uint SlabDiffuseTransmissionEncodeColor(float3 c)
{
    const uint3 u = uint3(floor(saturate(c) * 1023.0f + 0.5f));
    return u.x | (u.y << 10) | (u.z << 20);
}

struct SlabExtensionDiffuseTransmission : ISlabInteriorExtension
{
    SlabSurfaceInterior Interior(SlabSurfaceExtension e)
    {
        SlabSurfaceInterior m = SlabSurfaceInteriorNone();
        m.thinWalled = true;
        const float t = saturate(e.p0.w);
        m.diffuseTransmission = float4(e.p0.rgb * t, t);
        return m;
    }

    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        e.p0 = float4(float(words0.z & 1023u), float((words0.z >> 10) & 1023u), float((words0.z >> 20) & 1023u), 0.0f) * (1.0f / 1023.0f);
        e.p0.w = float(words0.y & 0xffffu) * (1.0f / 65535.0f);
        return e;
    }

    // Encode: the weight (0) clamped to [0, 1] as a unorm16, the colour (white) clamped to [0, 1] in ten bits a channel.
    void Encode(float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)
    {
        const float weight = count > 0u ? parameters0.x : 0.0f;
        const float3 color = float3(count > 1u ? parameters0.y : 1.0f, count > 2u ? parameters0.z : 1.0f, count > 3u ? parameters0.w : 1.0f);
        words0 = uint4(0u, uint(floor(saturate(weight) * 65535.0f + 0.5f)), SlabDiffuseTransmissionEncodeColor(color), 0u);
        words1 = uint4(0u, 0u, 0u, 0u);
    }
};

#endif // SLAB_EXTENSION_DIFFUSE_TRANSMISSION_HLSLI
