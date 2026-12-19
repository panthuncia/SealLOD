#ifndef SLAB_EXTENSION_SPECULAR_TRANSMISSION_HLSLI
#define SLAB_EXTENSION_SPECULAR_TRANSMISSION_HLSLI

// SPECULAR_TRANSMISSION (SLAB_EXTENSION_KIND_SPECULAR_TRANSMISSION, id 17): the materials module's built-in dielectric
// transmission (OP10.9), an Interior extension registered for every host with INTERIOR. Weight t of its closure's diffuse is
// replaced by transmission through the closure's specular interface (KHR_materials_transmission, OpenPBR and standard_surface
// transmission_*), tinted by colour c, with dispersion 20 / V_d. The surface folds it into its Slab closure (surfaceLighting.hlsli
// MaterialsLightingPrepare, slabSurface.hlsli SlabSurfaceFoldInteriors): the diffuse albedo times 1 - t, p2.w the packed albedo t c
// with the thin-walled bit (no INTERIOR volume on the closure) and the dispersion (slabClosureSlab.hlsli's lobe). CPU twin: SlabCore
// SlabExtensionsGltf.cpp (SpecularTransmissionExtensionModel).
//
// Stored words: 1 the weight as a unorm16 (bits 0-15) and the dispersion in sixteenths (bits 16-20), 2 the colour as three 10-bit
// unorms, red low. Payload p0 = (colour, weight), p1.x = dispersion.

uint SlabSpecularTransmissionEncodeColor(float3 c)
{
    const uint3 u = uint3(floor(saturate(c) * 1023.0f + 0.5f));
    return u.x | (u.y << 10) | (u.z << 20);
}

struct SlabExtensionSpecularTransmission : ISlabInteriorExtension
{
    SlabSurfaceInterior Interior(SlabSurfaceExtension e)
    {
        SlabSurfaceInterior m = SlabSurfaceInteriorNone();
        const float t = saturate(e.p0.w);
        m.specularTransmission = float4(e.p0.rgb * t, t);
        m.dispersion = e.p1.x;
        return m;
    }

    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        e.p0 = float4(float(words0.z & 1023u), float((words0.z >> 10) & 1023u), float((words0.z >> 20) & 1023u), 0.0f) * (1.0f / 1023.0f);
        e.p0.w = float(words0.y & 0xffffu) * (1.0f / 65535.0f);
        e.p1.x = float((words0.y >> 16) & 31u) * (1.0f / 16.0f);
        return e;
    }

    // Encode: the weight (0) clamped to [0, 1] as a unorm16, the colour (white) clamped to [0, 1] in ten bits a channel, the dispersion
    // (0) in sixteenths clamped to [0, 31].
    void Encode(float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)
    {
        const float weight = count > 0u ? parameters0.x : 0.0f;
        const float3 color = float3(count > 1u ? parameters0.y : 1.0f, count > 2u ? parameters0.z : 1.0f, count > 3u ? parameters0.w : 1.0f);
        const float dispersion = count > 4u ? parameters1.x : 0.0f;
        const uint d = uint(floor(clamp(dispersion, 0.0f, 31.0f / 16.0f) * 16.0f + 0.5f));
        words0 = uint4(0u, uint(floor(saturate(weight) * 65535.0f + 0.5f)) | (d << 16), SlabSpecularTransmissionEncodeColor(color), 0u);
        words1 = uint4(0u, 0u, 0u, 0u);
    }
};

#endif // SLAB_EXTENSION_SPECULAR_TRANSMISSION_HLSLI
