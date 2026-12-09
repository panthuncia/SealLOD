// Deferred dispatch classification (docs/material/Slab_Implementation_Plan.md P4.2; TG §6.3, S23 p. 78). After the
// surface is resolved, every 8 x 8 tile is classified from its headers, and DeferredShadingPass shades the classes separately
// through indirect dispatches (SlabTileClassificationPasses.h). A pixel's lighting class is its layout-7 header's
// (MaterialsClassifyHeader, plan §6.3): small and general pixels are complex; every other pixel, sky and domain pixels
// included, is simple.
//
// Materials::Slab::TileArgs (uint[14]):
//   [0..2]   complex tiles: groups, 1, 1
//   [3..5]   simple tiles: groups, 1, 1
//   [6..8]   small pixels: groups of 64, 1, 1
//   [9]      small pixel count
//   [10..12] general pixels: groups of 64, 1, 1
//   [13]     general pixel count
// Materials::Slab::TileList: complex tiles from 0, simple tiles from the tile count (root constant 1), each x | y << 16.
// Materials::Slab::PixelList: small pixels from 0, general pixels from the general base (root constant 2 here, 0 in finalize),
// x | y << 16, each list padded with SLAB_TILE_LIST_END to a multiple of 64.
//
// Modes (root constant 0): SLAB_TILE_MODE_TILES, a tile with any complex pixel goes to the complex list whole, every other
// tile to the simple list; SLAB_TILE_MODE_PIXELS, complex pixels go to their class's pixel list one by one and every tile
// with any other pixel goes to the simple list (whose shader skips the complex ones), so complex work is fully packed at the
// cost of spatial locality.

#include "include/cbuffers.hlsli"
#include "MaterialsShaders/include/surfaceHeader.hlsli"

#define SLAB_TILE_MODE_TILES 1u
#define SLAB_TILE_MODE_PIXELS 2u
#define SLAB_TILE_LIST_END 0xFFFFFFFFu

#define SLAB_TILE_ARGS_UINTS 14u

groupshared uint g_smallCount;
groupshared uint g_generalCount;
groupshared uint g_simpleCount;
groupshared uint g_smallBase;
groupshared uint g_generalBase;

uint SlabTilePixelClass(uint2 pixel)
{
    Texture2D<uint> header = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    return MaterialsClassifyHeader(header[pixel]);
}

[numthreads(16, 1, 1)]
void SlabTileResetCS(uint3 id : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::TileArgs)];
    if (id.x < SLAB_TILE_ARGS_UINTS)
    {
        // Counts (0, 3, 6, 9, 10, 13) zero; the dispatches' y and z one.
        const bool count = id.x == 0u || id.x == 3u || id.x == 6u || id.x == 9u || id.x == 10u || id.x == 13u;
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
        g_generalCount = 0u;
        g_simpleCount = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint2 pixel = dispatchThreadId.xy;
    const bool inside = pixel.x < perFrame.screenResX && pixel.y < perFrame.screenResY;
    const uint pixelClass = inside ? SlabTilePixelClass(pixel) : MATERIALS_LIGHTING_BACKGROUND;
    const bool small = pixelClass == MATERIALS_LIGHTING_SMALL;
    const bool general = pixelClass == MATERIALS_LIGHTING_GENERAL;
    uint slot = 0u;
    if (small)
    {
        InterlockedAdd(g_smallCount, 1u, slot);
    }
    else if (general)
    {
        InterlockedAdd(g_generalCount, 1u, slot);
    }
    else if (inside)
    {
        InterlockedAdd(g_simpleCount, 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    const uint complexCount = g_smallCount + g_generalCount;

    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::TileArgs)];
    RWStructuredBuffer<uint> tiles = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::TileList)];
    const uint packedTile = groupId.x | (groupId.y << 16u);
    if (mode == SLAB_TILE_MODE_PIXELS)
    {
        if (groupIndex == 0u)
        {
            uint smallBase = 0u;
            uint generalSlot = 0u;
            if (g_smallCount > 0u)
            {
                InterlockedAdd(args[9], g_smallCount, smallBase);
            }
            if (g_generalCount > 0u)
            {
                InterlockedAdd(args[13], g_generalCount, generalSlot);
            }
            g_smallBase = smallBase;
            g_generalBase = generalBase + generalSlot;
            if (g_simpleCount > 0u)
            {
                uint tile;
                InterlockedAdd(args[3], 1u, tile);
                tiles[tileCount + tile] = packedTile;
            }
        }
        GroupMemoryBarrierWithGroupSync();
        if (small || general)
        {
            RWStructuredBuffer<uint> pixels = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::PixelList)];
            pixels[(small ? g_smallBase : g_generalBase) + slot] = pixel.x | (pixel.y << 16u);
        }
        return;
    }
    if (groupIndex == 0u && (complexCount + g_simpleCount) > 0u)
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
    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::TileArgs)];
    RWStructuredBuffer<uint> pixels = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::PixelList)];
    const uint generalBase = UintRootConstant0;
    const uint smallCount = args[9];
    const uint smallGroups = (smallCount + 63u) / 64u;
    const uint generalCount = args[13];
    const uint generalGroups = (generalCount + 63u) / 64u;
    if (id.x == 0u)
    {
        args[6] = smallGroups;
        args[10] = generalGroups;
    }
    if (smallCount + id.x < smallGroups * 64u)
    {
        pixels[smallCount + id.x] = SLAB_TILE_LIST_END;
    }
    if (generalCount + id.x < generalGroups * 64u)
    {
        pixels[generalBase + generalCount + id.x] = SLAB_TILE_LIST_END;
    }
}
