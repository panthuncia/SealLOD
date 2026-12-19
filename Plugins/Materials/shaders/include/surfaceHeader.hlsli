#ifndef MATERIALS_SURFACE_HEADER_HLSLI
#define MATERIALS_SURFACE_HEADER_HLSLI

// The layout-11 header (docs/material/Materials_Storage_Layout.md §3) and the lighting classes it selects (plan §6.3). Apart
// from surfaceRecord.hlsli so a pass that only classifies pixels (tile classification, domain checks) needs no closure
// tables.

#define MATERIALS_RECORD_LAYOUT_VERSION 11u

// Header bits (§3).
#define MATERIALS_HEADER_SIMPLE (1u << 12)
#define MATERIALS_HEADER_DOMAIN (1u << 13)
#define MATERIALS_HEADER_OVERLAY (1u << 14)
#define MATERIALS_HEADER_STATE_SUM (1u << 15)
#define MATERIALS_HEADER_SLAB (1u << 16)
#define MATERIALS_HEADER_FUZZ (1u << 17)
#define MATERIALS_HEADER_REGISTERED (1u << 18)
#define MATERIALS_HEADER_EXTENSIONS (1u << 19)
#define MATERIALS_HEADER_DIELECTRIC_COVER (1u << 20)
#define MATERIALS_HEADER_FUZZ_COVER (1u << 21)
#define MATERIALS_HEADER_OPAQUE_COVER (1u << 22)
#define MATERIALS_HEADER_EXTENSION_TABLE (1u << 23)
// Layout 9 (OP10.4): some closure carries an Interior extension (the medium beneath it): the pixels the interior passes touch.
#define MATERIALS_HEADER_INTERIOR (1u << 24)
// Layout 10 (OP10.6): some closure carries a SUBSURFACE extension (a volumetric subsurface): the pixels the subsurface passes
// (OP10.7, OP10.8) touch. Set with MATERIALS_HEADER_INTERIOR.
// Layout 11 (OP10.8, D149): also on a simple pixel (MATERIALS_HEADER_SIMPLE), a lone Slab closure whose only extension is
// SUBSURFACE: lit from the guide targets, and its record is the extension's one unit (four words; surfaceRecord.hlsli
// MaterialsSimpleSubsurfaceWords).
#define MATERIALS_HEADER_SUBSURFACE (1u << 25)
// The SUBSURFACE kind's id (SlabCore SlabKindIds.h kSubsurfaceExtensionId): the encoders test it rather than
// SLAB_EXTENSION_KIND_SUBSURFACE, which the registered kinds' file defines after this header in some programs (D152).
#define MATERIALS_SUBSURFACE_EXTENSION_ID 31u
#define MATERIALS_HEADER_WRITTEN (1u << 31)

// The two headers a writer can emit without an encoder: a simple slab (one Slab closure in the guide targets) and a domain
// pixel (a contributor's own BSDF; no closure).
#define MATERIALS_HEADER_SIMPLE_SLAB (MATERIALS_RECORD_LAYOUT_VERSION | (1u << 4) | MATERIALS_HEADER_SIMPLE | MATERIALS_HEADER_SLAB | MATERIALS_HEADER_WRITTEN)
#define MATERIALS_HEADER_DOMAIN_PIXEL (MATERIALS_RECORD_LAYOUT_VERSION | MATERIALS_HEADER_DOMAIN | MATERIALS_HEADER_WRITTEN)

// Lighting classes (plan §6.3; SlabRecord.h LightingClass). Ordered: a tile's class is the largest of its pixels'.
#define MATERIALS_LIGHTING_BACKGROUND 0u
#define MATERIALS_LIGHTING_DOMAIN 1u
#define MATERIALS_LIGHTING_SIMPLE 2u
#define MATERIALS_LIGHTING_SMALL 3u
#define MATERIALS_LIGHTING_GENERAL 4u

uint MaterialsHeaderVersion(uint h) { return h & 0xfu; }
uint MaterialsHeaderClosures(uint h) { return (h >> 4) & 0x7u; }
uint MaterialsHeaderCovers(uint h) { return (h >> 7) & 0x7u; }
uint MaterialsHeaderExtraBases(uint h) { return (h >> 10) & 0x3u; }
bool MaterialsHeaderIsDomain(uint h) { return (h & MATERIALS_HEADER_DOMAIN) != 0u; }

uint MaterialsClassifyHeader(uint h)
{
    if (h == 0u)
    {
        return MATERIALS_LIGHTING_BACKGROUND;
    }
    if ((h & MATERIALS_HEADER_DOMAIN) != 0u)
    {
        return MATERIALS_LIGHTING_DOMAIN;
    }
    if ((h & MATERIALS_HEADER_SIMPLE) != 0u)
    {
        return MATERIALS_LIGHTING_SIMPLE;
    }
    if (MaterialsHeaderClosures(h) <= 2u && MaterialsHeaderCovers(h) <= 1u && (h & MATERIALS_HEADER_REGISTERED) == 0u && MaterialsHeaderExtraBases(h) <= 1u
        && (h & MATERIALS_HEADER_EXTENSION_TABLE) == 0u)
    {
        return MATERIALS_LIGHTING_SMALL;
    }
    return MATERIALS_LIGHTING_GENERAL;
}

#endif // MATERIALS_SURFACE_HEADER_HLSLI
