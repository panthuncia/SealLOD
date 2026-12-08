#ifndef SLAB_BINDING_SPAN_HLSLI
#define SLAB_BINDING_SPAN_HLSLI

// The pure part of material binding spans (materialBindingSpan.hlsli; CPU: include/BasicRenderer/Materials/
// MaterialBindingSpans.h): the entry layout and the role lookup. No resources, so SlabGpuTests runs it on WARP against the
// CPU's MaterialBindingSpanIndex and packing.

#define MATERIAL_BINDING_ROLE_COAT_COLOR 0u
#define MATERIAL_BINDING_ROLE_COAT_WEIGHT 1u
#define MATERIAL_BINDING_ROLE_COAT_ROUGHNESS 2u
#define MATERIAL_BINDING_ROLE_FUZZ_COLOR 3u
#define MATERIAL_BINDING_ROLE_FUZZ_WEIGHT 4u
#define MATERIAL_BINDING_ROLE_FUZZ_ROUGHNESS 5u
#define MATERIAL_BINDING_ROLE_FIRST_ADDITIONAL 8u
#define MATERIAL_BINDING_INVALID_INDEX 0xFFFFFFFFu

struct MaterialBindingSpanEntry
{
    uint descriptorIndex;    // the material's own SRV (white fallback until the streamed image is published)
    uint samplerIndex;
    uint streamingTextureID; // 0: not streamed
    uint packedRole;         // role: bits 0-7; UV set: 8-15; channel swizzle, 2 bits a component: 16-23
};

uint MaterialBindingEntryRole(MaterialBindingSpanEntry entry) { return entry.packedRole & 0xFFu; }
uint MaterialBindingEntryUvSet(MaterialBindingSpanEntry entry) { return (entry.packedRole >> 8u) & 0xFFu; }
uint MaterialBindingEntryChannel(MaterialBindingSpanEntry entry, uint component)
{
    return (entry.packedRole >> (16u + 2u * component)) & 3u;
}
uint4 MaterialBindingEntryChannels(MaterialBindingSpanEntry entry)
{
    return uint4(MaterialBindingEntryChannel(entry, 0u), MaterialBindingEntryChannel(entry, 1u),
        MaterialBindingEntryChannel(entry, 2u), MaterialBindingEntryChannel(entry, 3u));
}

bool MaterialBindingSpanHasRole(uint roleMask, uint role) { return ((roleMask >> role) & 1u) != 0u; }
// The role's index in its span. Role 0's mask of lower roles is 0 (the shift by 32 in the general form is undefined).
uint MaterialBindingSpanIndex(uint roleMask, uint role)
{
    return role == 0u ? 0u : countbits(roleMask & (0xFFFFFFFFu >> (32u - role)));
}

#endif // SLAB_BINDING_SPAN_HLSLI
