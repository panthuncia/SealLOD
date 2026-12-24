// Deferred dispatch classification (docs/material/Slab_Implementation_Plan.md P4.2; TG §6.3, S23 p. 78). After the
// surface is resolved, every 8 x 8 tile is classified from its headers, and DeferredShadingPass shades the classes separately
// through indirect dispatches (SlabTileClassificationPasses.h). A pixel's lighting class is its layout-7 header's
// (MaterialsClassifyHeader, plan §6.3): small and general pixels are complex; every other pixel, sky and domain pixels
// included, is simple. The pixels modes split the general class by closure count: up to 3 closures (general) and 4 (general4,
// compiled programs only: docs/material/Materials_Program_Bins.md), so the common general permutation keeps its 3-closure size.
// They also split every complex class by the header's extensions bit: code a pixel cannot reach was up to half its shading (D176),
// so the small, general and general4 lists have no extension and their permutations leave that code out. With extensions a pixel is
// on the small extended, general extended or general4 extended list, or, of one closure, on the single list, for the general
// permutation sized for one (sized for 3, such a pixel cost 3.4x: D133, OP10.3). One closure without extensions is complex when its
// F90 is its own (a fitted slab's): the plain single list, for the same size without the extension code.
//
// Builtin::SlabTiles::TileArgs (uint[42]):
//   [0..2]   complex tiles: groups, 1, 1
//   [3..5]   simple tiles: groups, 1, 1
//   [6 + 4 i ..] pixel list i (SLAB_LIST_*): groups of 64, 1, 1, then the pixel count
// Builtin::SlabTiles::TileList: complex tiles from 0, simple tiles from the tile count (root constant 1), each x | y << 16.
// Builtin::SlabTiles::PixelList: five regions of the general base's size (root constant 2 here, 0 in finalize), each x | y << 16. A
// list fills its region up from the start or down from the end (kLists), and is padded with SLAB_TILE_LIST_END to a multiple of 64.
// Two lists share a region where no pixel is on both; a region has room for every pixel and both paddings. The subsurface list
// (OP10.8) holds every pixel whose header has a SUBSURFACE extension (MATERIALS_HEADER_SUBSURFACE), whatever its class and in every
// mode: the subsurface passes after lighting (RayTracedSubsurfacePass.h, ScreenSpaceSubsurfacePass.h) dispatch over it, so content
// without subsurface costs them nothing.
//
// Modes (root constant 0): SLAB_TILE_MODE_TILES, a tile with any complex pixel goes to the complex list whole, every other
// tile to the simple list; SLAB_TILE_MODE_PIXELS, complex pixels go to their class's pixel list one by one and every tile
// with any other pixel goes to the simple list (whose shader skips the complex ones), so complex work is fully packed at the
// cost of spatial locality. In both modes the general class's 4-closure pixels go to the general4 lists (OP5 stage 3f/3g):
// the tiles mode's tile shaders skip them, and a tile whose only complex pixels have 4 closures goes to the simple list. The
// single lists are the pixels modes' only (the tiles mode's any-class surface holds one closure as well as three).

#include "include/cbuffers.hlsli"
#include "MaterialsShaders/include/surfaceHeader.hlsli"

#define SLAB_TILE_MODE_TILES 1u
#define SLAB_TILE_MODE_PIXELS 2u
#define SLAB_TILE_LIST_END 0xFFFFFFFFu

#define SLAB_TILE_GENERAL_CLOSURES 3u

// The pixel lists, as SlabTileClassificationPasses.h's argument offsets have them.
#define SLAB_LIST_SMALL 0u
#define SLAB_LIST_GENERAL 1u
#define SLAB_LIST_GENERAL4 2u
#define SLAB_LIST_SINGLE 3u
#define SLAB_LIST_SUBSURFACE 4u
#define SLAB_LIST_SMALL_EXTENDED 5u
#define SLAB_LIST_GENERAL_EXTENDED 6u
#define SLAB_LIST_GENERAL4_EXTENDED 7u
#define SLAB_LIST_PLAIN_SINGLE 8u
#define SLAB_LIST_COUNT 9u
#define SLAB_LIST_NONE SLAB_LIST_COUNT
#define SLAB_TILE_ARGS_UINTS (6u + 4u * SLAB_LIST_COUNT)

// Per list: its region, and whether it fills that from the end down (deferred.hlsl DeferredPixel reads it so).
static const uint2 kLists[SLAB_LIST_COUNT] = { uint2(0u, 0u), uint2(1u, 0u), uint2(2u, 0u), uint2(3u, 0u), uint2(4u, 0u), uint2(0u, 1u), uint2(2u, 1u),
    uint2(3u, 1u), uint2(1u, 1u) };

uint ListArgs(uint list)
{
    return 6u + 4u * list;
}

// Where a list's entry is.
uint ListEntry(uint list, uint generalBase, uint index)
{
    return kLists[list].y != 0u ? (kLists[list].x + 1u) * generalBase - 1u - index : kLists[list].x * generalBase + index;
}

groupshared uint g_count[SLAB_LIST_COUNT]; // the group's pixels per list
groupshared uint g_first[SLAB_LIST_COUNT]; // where they start in it
groupshared uint g_simpleCount;

[numthreads(64, 1, 1)]
void SlabTileResetCS(uint3 id : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::TileArgs)];
    if (id.x < SLAB_TILE_ARGS_UINTS)
    {
        // The dispatches' y and z are one; group and pixel counts zero.
        const bool one = id.x < 6u ? id.x % 3u != 0u : ((id.x - 6u) & 3u) == 1u || ((id.x - 6u) & 3u) == 2u;
        args[id.x] = one ? 1u : 0u;
    }
}

// The list of a complex pixel, SLAB_LIST_NONE for another. In the tiles mode only the 4-closure lists are used: the tile's
// surface holds the others.
uint ComplexPixelList(uint header, uint pixelClass)
{
    if (pixelClass != MATERIALS_LIGHTING_SMALL && pixelClass != MATERIALS_LIGHTING_GENERAL)
    {
        return SLAB_LIST_NONE;
    }
    const uint closures = MaterialsHeaderClosures(header);
    if (MaterialsHeaderHasExtensions(header))
    {
        return closures == 1u ? SLAB_LIST_SINGLE : pixelClass == MATERIALS_LIGHTING_SMALL ? SLAB_LIST_SMALL_EXTENDED
            : closures > SLAB_TILE_GENERAL_CLOSURES ? SLAB_LIST_GENERAL4_EXTENDED : SLAB_LIST_GENERAL_EXTENDED;
    }
    return closures == 1u ? SLAB_LIST_PLAIN_SINGLE : pixelClass == MATERIALS_LIGHTING_SMALL ? SLAB_LIST_SMALL : closures > SLAB_TILE_GENERAL_CLOSURES ? SLAB_LIST_GENERAL4 : SLAB_LIST_GENERAL;
}

[numthreads(8, 8, 1)]
void SlabTileClassifyCS(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const uint mode = UintRootConstant0;
    const uint tileCount = UintRootConstant1;
    const uint generalBase = UintRootConstant2;
    if (groupIndex < SLAB_LIST_COUNT)
    {
        g_count[groupIndex] = 0u;
    }
    if (groupIndex == 0u)
    {
        g_simpleCount = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint2 pixel = dispatchThreadId.xy;
    const bool inside = pixel.x < perFrame.screenResX && pixel.y < perFrame.screenResY;
    Texture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    const uint header = inside ? headers[pixel] : 0u;
    // A pixel's lists: its class's and, whatever that is, the subsurface one.
    const uint list = ComplexPixelList(header, inside ? MaterialsClassifyHeader(header) : MATERIALS_LIGHTING_BACKGROUND);
    const bool subsurface = inside && (header & MATERIALS_HEADER_SUBSURFACE) != 0u;
    uint slot = 0u;
    uint subsurfaceSlot = 0u;
    if (list != SLAB_LIST_NONE)
    {
        InterlockedAdd(g_count[list], 1u, slot);
    }
    else if (inside)
    {
        InterlockedAdd(g_simpleCount, 1u);
    }
    if (subsurface)
    {
        InterlockedAdd(g_count[SLAB_LIST_SUBSURFACE], 1u, subsurfaceSlot);
    }
    GroupMemoryBarrierWithGroupSync();

    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::TileArgs)];
    const bool pixels = mode == SLAB_TILE_MODE_PIXELS;
    if (groupIndex < SLAB_LIST_COUNT)
    {
        const bool listed = pixels || groupIndex == SLAB_LIST_GENERAL4 || groupIndex == SLAB_LIST_GENERAL4_EXTENDED || groupIndex == SLAB_LIST_SUBSURFACE;
        uint first = 0u;
        if (listed && g_count[groupIndex] > 0u)
        {
            InterlockedAdd(args[ListArgs(groupIndex) + 3u], g_count[groupIndex], first);
        }
        g_first[groupIndex] = first;
    }
    GroupMemoryBarrierWithGroupSync();

    RWStructuredBuffer<uint> entries = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::PixelList)];
    const uint packedPixel = pixel.x | (pixel.y << 16u);
    if (list != SLAB_LIST_NONE && (pixels || list == SLAB_LIST_GENERAL4 || list == SLAB_LIST_GENERAL4_EXTENDED))
    {
        entries[ListEntry(list, generalBase, g_first[list] + slot)] = packedPixel;
    }
    if (subsurface)
    {
        entries[ListEntry(SLAB_LIST_SUBSURFACE, generalBase, g_first[SLAB_LIST_SUBSURFACE] + subsurfaceSlot)] = packedPixel;
    }
    if (groupIndex == 0u)
    {
        // The pixels modes list a tile as simple if it has a simple pixel. The tiles mode lists every tile with a pixel: as complex
        // if it has a complex pixel of up to 3 closures, else as simple (whose shader skips the 4-closure ones).
        const uint fourClosures = g_count[SLAB_LIST_GENERAL4] + g_count[SLAB_LIST_GENERAL4_EXTENDED];
        const uint tileComplex = g_count[SLAB_LIST_SMALL] + g_count[SLAB_LIST_GENERAL] + g_count[SLAB_LIST_SINGLE] + g_count[SLAB_LIST_SMALL_EXTENDED]
            + g_count[SLAB_LIST_GENERAL_EXTENDED] + g_count[SLAB_LIST_PLAIN_SINGLE];
        RWStructuredBuffer<uint> tiles = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::TileList)];
        const uint packedTile = groupId.x | (groupId.y << 16u);
        uint tile;
        if (!pixels && tileComplex > 0u)
        {
            InterlockedAdd(args[0], 1u, tile);
            tiles[tile] = packedTile;
        }
        else if (g_simpleCount > 0u || (!pixels && fourClosures > 0u))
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
    RWStructuredBuffer<uint> entries = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::PixelList)];
    [unroll]
    for (uint list = 0u; list < SLAB_LIST_COUNT; ++list)
    {
        const uint count = args[ListArgs(list) + 3u];
        const uint groups = (count + 63u) / 64u;
        if (id.x == 0u)
        {
            args[ListArgs(list)] = groups;
        }
        if (count + id.x < groups * 64u)
        {
            entries[ListEntry(list, UintRootConstant0, count + id.x)] = SLAB_TILE_LIST_END;
        }
    }
}
