// Deferred dispatch classification (docs/material/Slab_Implementation_Plan.md P4.2; TG §6.3, S23 p. 78). After the
// surface is resolved, every 8 x 8 tile is classified from its headers, and DeferredShadingPass shades the classes separately
// through indirect dispatches (SlabTileClassificationPasses.h). A pixel's lighting class is its layout-7 header's
// (MaterialsClassifyHeader, plan §6.3): small and general pixels are complex; every other pixel, sky and domain pixels
// included, is simple. The pixels modes split the general class by closure count: up to 3 closures (general) and 4 (general4,
// compiled programs only: docs/material/Materials_Program_Bins.md), so the common general permutation keeps its 3-closure size.
// They also split the pixels of at most two closures by the header's extensions bit: the small list has none, and its permutation
// leaves the extension code out, which was half a layered pixel's shading (D176). With extensions, a pixel of two closures is on the
// small extended list, for the small permutation with that code, and one of one closure on the single list, for the general
// permutation sized for one closure (sized for 3, such a pixel cost 3.4x: D133, OP10.3).
//
// Builtin::SlabTiles::TileArgs (uint[30]):
//   [0..2]   complex tiles: groups, 1, 1
//   [3..5]   simple tiles: groups, 1, 1
//   [6..8]   small pixels: groups of 64, 1, 1
//   [9]      small pixel count
//   [10..12] general pixels: groups of 64, 1, 1
//   [13]     general pixel count
//   [14..16] general4 pixels: groups of 64, 1, 1
//   [17]     general4 pixel count
//   [18..20] single pixels: groups of 64, 1, 1
//   [21]     single pixel count
//   [22..24] subsurface pixels: groups of 64, 1, 1 (OP10.8)
//   [25]     subsurface pixel count
//   [26..28] small extended pixels: groups of 64, 1, 1
//   [29]     small extended pixel count
// Builtin::SlabTiles::TileList: complex tiles from 0, simple tiles from the tile count (root constant 1), each x | y << 16.
// Builtin::SlabTiles::PixelList: small pixels from 0, general pixels from the general base (root constant 2 here, 0 in finalize),
// general4 pixels from twice it, single pixels from three times it, subsurface pixels from four times it, x | y << 16, each list
// padded with SLAB_TILE_LIST_END to a multiple of 64. The small extended pixels fill the small list's region down from the general
// base (entry i at base - 1 - i): a pixel is on one of the two, and the region has room for both lists' padding. The subsurface list (OP10.8) holds every pixel whose header has a SUBSURFACE
// extension (MATERIALS_HEADER_SUBSURFACE), whatever its class and in every mode: the subsurface passes after lighting
// (RayTracedSubsurfacePass.h, ScreenSpaceSubsurfacePass.h) dispatch over it, so content without subsurface costs them nothing.
//
// Modes (root constant 0): SLAB_TILE_MODE_TILES, a tile with any complex pixel goes to the complex list whole, every other
// tile to the simple list; SLAB_TILE_MODE_PIXELS, complex pixels go to their class's pixel list one by one and every tile
// with any other pixel goes to the simple list (whose shader skips the complex ones), so complex work is fully packed at the
// cost of spatial locality. In both modes the general class's 4-closure pixels go to the general4 pixel list (OP5 stage 3f/3g):
// the tiles mode's tile shaders skip them, and a tile whose only complex pixels have 4 closures goes to the simple list. The
// single list is the pixels modes' only (the tiles mode's any-class surface holds one closure as well as three).

#include "include/cbuffers.hlsli"
#include "MaterialsShaders/include/surfaceHeader.hlsli"

#define SLAB_TILE_MODE_TILES 1u
#define SLAB_TILE_MODE_PIXELS 2u
#define SLAB_TILE_LIST_END 0xFFFFFFFFu

#define SLAB_TILE_ARGS_UINTS 30u
#define SLAB_TILE_GENERAL_CLOSURES 3u

groupshared uint g_singleCount;
groupshared uint g_singleBase;
groupshared uint g_subsurfaceCount;
groupshared uint g_subsurfaceBase;
groupshared uint g_smallCount;
groupshared uint g_generalCount;
groupshared uint g_simpleCount;
groupshared uint g_smallBase;
groupshared uint g_smallExtendedCount;
groupshared uint g_smallExtendedBase;
groupshared uint g_generalBase;
groupshared uint g_general4Count;
groupshared uint g_general4Base;

[numthreads(32, 1, 1)]
void SlabTileResetCS(uint3 id : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::TileArgs)];
    if (id.x < SLAB_TILE_ARGS_UINTS)
    {
        // Counts (0, 3, 6, 9, 10, 13, 14, 17, 18, 21, 22, 25, 26, 29) zero; the dispatches' y and z one.
        const bool count = id.x == 0u || id.x == 3u || id.x == 6u || id.x == 9u || id.x == 10u || id.x == 13u || id.x == 14u || id.x == 17u
            || id.x == 18u || id.x == 21u || id.x == 22u || id.x == 25u
            || id.x == 26u || id.x == 29u;
        args[id.x] = count ? 0u : 1u;
    }
}

[numthreads(8, 8, 1)]
void SlabTileClassifyCS(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const uint mode = UintRootConstant0;
    const uint tileCount = UintRootConstant1;
    const uint generalBase = UintRootConstant2;
    if (groupIndex == 0u)
    {
        g_smallCount = 0u;
        g_smallExtendedCount = 0u;
        g_generalCount = 0u;
        g_simpleCount = 0u;
        g_general4Count = 0u;
        g_singleCount = 0u;
        g_subsurfaceCount = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint2 pixel = dispatchThreadId.xy;
    const bool inside = pixel.x < perFrame.screenResX && pixel.y < perFrame.screenResY;
    Texture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    const uint header = inside ? headers[pixel] : 0u;
    const uint pixelClass = inside ? MaterialsClassifyHeader(header) : MATERIALS_LIGHTING_BACKGROUND;
    const bool complexPixel = pixelClass == MATERIALS_LIGHTING_SMALL || pixelClass == MATERIALS_LIGHTING_GENERAL;
    // The pixels with extensions of one closure (D133) and of two (D176): counted apart in both modes, listed apart only in the
    // pixels modes.
    const bool single = complexPixel && MaterialsHeaderHasExtensions(header) && MaterialsHeaderClosures(header) == 1u;
    const bool smallExtended = pixelClass == MATERIALS_LIGHTING_SMALL && MaterialsHeaderHasExtensions(header) && !single;
    const bool small = pixelClass == MATERIALS_LIGHTING_SMALL && !single && !smallExtended;
    // Listed in both modes: the tiles mode's any-class tile surface holds 3 closures, so it skips these pixels.
    const bool general4 = pixelClass == MATERIALS_LIGHTING_GENERAL && MaterialsHeaderClosures(header) > SLAB_TILE_GENERAL_CLOSURES;
    const bool general = pixelClass == MATERIALS_LIGHTING_GENERAL && !general4 && !single;
    // The subsurface list (OP10.8): any class, both modes.
    const bool subsurface = inside && (header & MATERIALS_HEADER_SUBSURFACE) != 0u;
    uint subsurfaceSlot = 0u;
    if (subsurface)
    {
        InterlockedAdd(g_subsurfaceCount, 1u, subsurfaceSlot);
    }
    uint slot = 0u;
    if (single)
    {
        InterlockedAdd(g_singleCount, 1u, slot);
    }
    else if (small)
    {
        InterlockedAdd(g_smallCount, 1u, slot);
    }
    else if (smallExtended)
    {
        InterlockedAdd(g_smallExtendedCount, 1u, slot);
    }
    else if (general)
    {
        InterlockedAdd(g_generalCount, 1u, slot);
    }
    else if (general4)
    {
        InterlockedAdd(g_general4Count, 1u, slot);
    }
    else if (inside)
    {
        InterlockedAdd(g_simpleCount, 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    // The tile shaders' complex classes: the general4 pixels are the pixel list's in both modes.
    const uint complexCount = g_smallCount + g_smallExtendedCount + g_generalCount + g_singleCount;

    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::TileArgs)];
    RWStructuredBuffer<uint> tiles = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::TileList)];
    const uint packedTile = groupId.x | (groupId.y << 16u);
    if (groupIndex == 0u)
    {
        uint subsurfaceBase = 0u;
        if (g_subsurfaceCount > 0u)
        {
            InterlockedAdd(args[25], g_subsurfaceCount, subsurfaceBase);
        }
        g_subsurfaceBase = 4u * generalBase + subsurfaceBase;
    }
    GroupMemoryBarrierWithGroupSync();
    if (subsurface)
    {
        RWStructuredBuffer<uint> subsurfacePixels = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::PixelList)];
        subsurfacePixels[g_subsurfaceBase + subsurfaceSlot] = pixel.x | (pixel.y << 16u);
    }
    if (mode == SLAB_TILE_MODE_PIXELS)
    {
        if (groupIndex == 0u)
        {
            uint smallBase = 0u;
            uint smallExtendedSlot = 0u;
            uint generalSlot = 0u;
            uint general4Slot = 0u;
            uint singleSlot = 0u;
            if (g_singleCount > 0u)
            {
                InterlockedAdd(args[21], g_singleCount, singleSlot);
            }
            if (g_smallCount > 0u)
            {
                InterlockedAdd(args[9], g_smallCount, smallBase);
            }
            if (g_smallExtendedCount > 0u)
            {
                InterlockedAdd(args[29], g_smallExtendedCount, smallExtendedSlot);
            }
            if (g_generalCount > 0u)
            {
                InterlockedAdd(args[13], g_generalCount, generalSlot);
            }
            if (g_general4Count > 0u)
            {
                InterlockedAdd(args[17], g_general4Count, general4Slot);
            }
            g_smallBase = smallBase;
            g_smallExtendedBase = generalBase - 1u - smallExtendedSlot;
            g_generalBase = generalBase + generalSlot;
            g_general4Base = 2u * generalBase + general4Slot;
            g_singleBase = 3u * generalBase + singleSlot;
            if (g_simpleCount > 0u)
            {
                uint tile;
                InterlockedAdd(args[3], 1u, tile);
                tiles[tileCount + tile] = packedTile;
            }
        }
        GroupMemoryBarrierWithGroupSync();
        if (single || small || general || general4)
        {
            RWStructuredBuffer<uint> pixels = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::PixelList)];
            const uint base = single ? g_singleBase : small ? g_smallBase : general ? g_generalBase : g_general4Base;
            pixels[base + slot] = pixel.x | (pixel.y << 16u);
        }
        else if (smallExtended)
        {
            RWStructuredBuffer<uint> pixels = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::PixelList)];
            pixels[g_smallExtendedBase - slot] = pixel.x | (pixel.y << 16u);
        }
        return;
    }
    // Tiles mode: the general4 pixels to their list, then the tile to the complex list if any other complex pixel is in it, else
    // to the simple list (whose shader skips the general4 pixels).
    if (groupIndex == 0u)
    {
        uint general4Slot = 0u;
        if (g_general4Count > 0u)
        {
            InterlockedAdd(args[17], g_general4Count, general4Slot);
        }
        g_general4Base = 2u * generalBase + general4Slot;
    }
    GroupMemoryBarrierWithGroupSync();
    if (general4)
    {
        RWStructuredBuffer<uint> pixels = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::PixelList)];
        pixels[g_general4Base + slot] = pixel.x | (pixel.y << 16u);
    }
    if (groupIndex == 0u && (complexCount + g_simpleCount + g_general4Count) > 0u)
    {
        uint tile;
        if (complexCount > 0u)
        {
            InterlockedAdd(args[0], 1u, tile);
            tiles[tile] = packedTile;
        }
        else
        {
            InterlockedAdd(args[3], 1u, tile);
            tiles[tileCount + tile] = packedTile;
        }
    }
}

// One group: each pixel list's groups of 64, and the list padded to them (root constant 0: the general list's base).
[numthreads(64, 1, 1)]
void SlabTileFinalizeCS(uint3 id : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::TileArgs)];
    RWStructuredBuffer<uint> pixels = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::PixelList)];
    const uint generalBase = UintRootConstant0;
    const uint smallCount = args[9];
    const uint smallGroups = (smallCount + 63u) / 64u;
    const uint smallExtendedCount = args[29];
    const uint smallExtendedGroups = (smallExtendedCount + 63u) / 64u;
    const uint generalCount = args[13];
    const uint generalGroups = (generalCount + 63u) / 64u;
    const uint general4Count = args[17];
    const uint general4Groups = (general4Count + 63u) / 64u;
    const uint singleCount = args[21];
    const uint singleGroups = (singleCount + 63u) / 64u;
    const uint subsurfaceCount = args[25];
    const uint subsurfaceGroups = (subsurfaceCount + 63u) / 64u;
    if (id.x == 0u)
    {
        args[22] = subsurfaceGroups;
        args[6] = smallGroups;
        args[26] = smallExtendedGroups;
        args[10] = generalGroups;
        args[14] = general4Groups;
        args[18] = singleGroups;
    }
    if (smallCount + id.x < smallGroups * 64u)
    {
        pixels[smallCount + id.x] = SLAB_TILE_LIST_END;
    }
    if (smallExtendedCount + id.x < smallExtendedGroups * 64u)
    {
        pixels[generalBase - 1u - smallExtendedCount - id.x] = SLAB_TILE_LIST_END;
    }
    if (generalCount + id.x < generalGroups * 64u)
    {
        pixels[generalBase + generalCount + id.x] = SLAB_TILE_LIST_END;
    }
    if (general4Count + id.x < general4Groups * 64u)
    {
        pixels[2u * generalBase + general4Count + id.x] = SLAB_TILE_LIST_END;
    }
    if (singleCount + id.x < singleGroups * 64u)
    {
        pixels[3u * generalBase + singleCount + id.x] = SLAB_TILE_LIST_END;
    }
    if (subsurfaceCount + id.x < subsurfaceGroups * 64u)
    {
        pixels[4u * generalBase + subsurfaceCount + id.x] = SLAB_TILE_LIST_END;
    }
}
