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
//   [0..2]   complex tiles: the dispatch's groups, one per tile (while classifying, [0] counts the tiles)
//   [3..5]   simple tiles, the same way
//   [6 + 4 i ..] pixel list i (SLAB_LIST_*): the dispatch's groups of 64, then the pixel count
// Builtin::SlabTiles::TileList: complex tiles from 0, simple tiles from the tile count (root constant 1), each x | y << 16.
// Builtin::SlabTiles::PixelList: the lists' lengths and entries (slabPixelLists.hlsli; root constant 2: the general base). The
// subsurface list (OP10.8) holds every pixel whose header has a SUBSURFACE extension (MATERIALS_HEADER_SUBSURFACE), whatever its
// class and in every mode: the subsurface passes after lighting (RayTracedSubsurfacePass.h, ScreenSpaceSubsurfacePass.h) dispatch over it, so content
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
#include "include/slabPixelLists.hlsli"

#define SLAB_TILE_MODE_TILES 1u
#define SLAB_TILE_MODE_PIXELS 2u

#define SLAB_TILE_GENERAL_CLOSURES 3u

#define SLAB_TILE_ARGS_UINTS (6u + 4u * SLAB_LIST_COUNT)

uint ListArgs(uint list)
{
    return 6u + 4u * list;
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
        entries[SlabListEntry(list, generalBase, g_first[list] + slot)] = packedPixel;
    }
    if (subsurface)
    {
        entries[SlabListEntry(SLAB_LIST_SUBSURFACE, generalBase, g_first[SLAB_LIST_SUBSURFACE] + subsurfaceSlot)] = packedPixel;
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

// One group: each list's length and its dispatch, split over X and Y.
[numthreads(1, 1, 1)]
void SlabTileFinalizeCS()
{
    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::TileArgs)];
    RWStructuredBuffer<uint> entries = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SlabTiles::PixelList)];
    for (uint list = 0u; list < SLAB_LIST_COUNT; ++list)
    {
        const uint at = ListArgs(list);
        const uint count = args[at + 3u];
        const uint3 groups = OrgDispatchGroups((count + SLAB_LIST_GROUP_PIXELS - 1u) / SLAB_LIST_GROUP_PIXELS);
        entries[list] = count;
        args[at] = groups.x;
        args[at + 1u] = groups.y;
        args[at + 2u] = groups.z;
    }
    for (uint tileList = 0u; tileList < 2u; ++tileList)
    {
        const uint tileAt = 3u * tileList;
        const uint tileCount = args[tileAt];
        const uint3 tileGroups = OrgDispatchGroups(tileCount);
        entries[SLAB_LIST_COMPLEX_TILES + tileList] = tileCount;
        args[tileAt] = tileGroups.x;
        args[tileAt + 1u] = tileGroups.y;
        args[tileAt + 2u] = tileGroups.z;
    }
}
