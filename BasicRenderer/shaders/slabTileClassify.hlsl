// Slab deferred dispatch classification (docs/material/Slab_Implementation_Plan.md P4.2; TG §6.3, S23 p. 78). After the
// surface is resolved, every 8 x 8 tile is classified from its slab headers, and DeferredShadingPass shades the classes
// separately through indirect dispatches (SlabTileClassificationPasses.h). A pixel is complex when its header stores two or
// more closures (a cover) or a glint (SlabHeaderIsComplex); every other pixel, sky and domain pixels (layout 5) included, is
// simple.
//
// Materials::Slab::TileArgs (uint[SLAB_TILE_ARGS_UINTS]):
//   [0..2]  complex tiles: groups, 1, 1      (SLAB_TILE_ARGS_COMPLEX_TILES)
//   [3..5]  simple tiles: groups, 1, 1       (SLAB_TILE_ARGS_SIMPLE_TILES)
//   [6..8]  complex pixels: groups of 64, 1, 1 (SLAB_TILE_ARGS_COMPLEX_PIXELS)
//   [9]     complex pixel count
// Materials::Slab::TileList: complex tiles from 0, simple tiles from the tile count (root constant 1), each x | y << 16.
// Materials::Slab::PixelList: complex pixels, x | y << 16, padded with SLAB_TILE_LIST_END to a multiple of 64.
//
// Modes (root constant 0): SLAB_TILE_MODE_TILES, a tile with any complex pixel goes to the complex list whole, every other
// tile to the simple list; SLAB_TILE_MODE_PIXELS, complex pixels go to the pixel list one by one and every tile with any
// other pixel goes to the simple list (whose shader skips the complex ones), so complex work is fully packed at the cost of
// spatial locality.

#include "include/cbuffers.hlsli"
#include "MaterialsShaders/include/slabStorage.hlsli"

#define SLAB_TILE_MODE_TILES 1u
#define SLAB_TILE_MODE_PIXELS 2u
#define SLAB_TILE_LIST_END 0xFFFFFFFFu

groupshared uint g_complexCount;
groupshared uint g_simpleCount;
groupshared uint g_pixelBase;

bool SlabTilePixelIsComplex(uint2 pixel)
{
    Texture2D<uint> header = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    const SlabStorageHeader h = SlabDecodeHeader(header[pixel]);
    return SlabHeaderIsComplex(h);
}

[numthreads(16, 1, 1)]
void SlabTileResetCS(uint3 id : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::TileArgs)];
    if (id.x < 10u)
    {
        args[id.x] = (id.x % 3u == 0u || id.x == 9u) ? 0u : 1u;
    }
}

[numthreads(8, 8, 1)]
void SlabTileClassifyCS(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const uint mode = UintRootConstant0;
    const uint tileCount = UintRootConstant1;
    if (groupIndex == 0u)
    {
        g_complexCount = 0u;
        g_simpleCount = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint2 pixel = dispatchThreadId.xy;
    const bool inside = pixel.x < perFrame.screenResX && pixel.y < perFrame.screenResY;
    const bool complex = inside && SlabTilePixelIsComplex(pixel);
    uint slot = 0u;
    if (complex)
    {
        InterlockedAdd(g_complexCount, 1u, slot);
    }
    else if (inside)
    {
        InterlockedAdd(g_simpleCount, 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::TileArgs)];
    RWStructuredBuffer<uint> tiles = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::TileList)];
    const uint packedTile = groupId.x | (groupId.y << 16u);
    if (mode == SLAB_TILE_MODE_PIXELS)
    {
        if (groupIndex == 0u)
        {
            uint base = 0u;
            if (g_complexCount > 0u)
            {
                InterlockedAdd(args[9], g_complexCount, base);
            }
            g_pixelBase = base;
            if (g_simpleCount > 0u)
            {
                uint tile;
                InterlockedAdd(args[3], 1u, tile);
                tiles[tileCount + tile] = packedTile;
            }
        }
        GroupMemoryBarrierWithGroupSync();
        if (complex)
        {
            RWStructuredBuffer<uint> pixels = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::PixelList)];
            pixels[g_pixelBase + slot] = pixel.x | (pixel.y << 16u);
        }
        return;
    }
    if (groupIndex == 0u && (g_complexCount + g_simpleCount) > 0u)
    {
        uint tile;
        if (g_complexCount > 0u)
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

// One group: the complex pixels' groups of 64, and the list padded to them.
[numthreads(64, 1, 1)]
void SlabTileFinalizeCS(uint3 id : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::TileArgs)];
    const uint count = args[9];
    const uint groups = (count + 63u) / 64u;
    if (id.x == 0u)
    {
        args[6] = groups;
    }
    if (count + id.x < groups * 64u)
    {
        RWStructuredBuffer<uint> pixels = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::PixelList)];
        pixels[count + id.x] = SLAB_TILE_LIST_END;
    }
}
