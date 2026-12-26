#ifndef SLAB_PIXEL_LISTS_HLSLI
#define SLAB_PIXEL_LISTS_HLSLI

// The lists of the deferred classification: slabTileClassify.hlsl fills them; deferred.hlsl and the subsurface passes run
// indirect dispatches over them (SlabTileClassificationPasses.h). Both sides find a list's entries, length and groups here.
//
// Builtin::SlabTiles::PixelList:
//   [0 .. SLAB_LIST_HEADER)   each list's length: the pixel lists by SLAB_LIST_*, then the two tile lists
//   then five regions of the general base's size (GeneralPixelListBase: every pixel of the screen), entries x | y << 16
// A list fills its region up from the start or down from the end (kSlabLists). Two lists share a region where no pixel is on both.
//
// A dispatch over a list has one group per 64 pixels, or per tile, split by OrgDispatchGroups: at 3840 x 2160 one list can need
// 129,600 groups, and a dimension holds 65,535. The split can run past the list's end, so a consumer's position is checked
// against the length.
#include "ORGModuleServices/Modules/orgDispatch.hlsli"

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
// The tile lists' lengths, after the pixel lists'. Their entries are in Builtin::SlabTiles::TileList.
#define SLAB_LIST_COMPLEX_TILES 9u
#define SLAB_LIST_SIMPLE_TILES 10u
#define SLAB_LIST_HEADER 16u
#define SLAB_LIST_GROUP_PIXELS 64u

// Per pixel list: its region, and whether it fills that from the end down.
static const uint2 kSlabLists[SLAB_LIST_COUNT] = { uint2(0u, 0u), uint2(1u, 0u), uint2(2u, 0u), uint2(3u, 0u), uint2(4u, 0u), uint2(0u, 1u),
    uint2(2u, 1u), uint2(3u, 1u), uint2(1u, 1u) };

// Where a pixel list's entry is in Builtin::SlabTiles::PixelList.
uint SlabListEntry(uint list, uint generalBase, uint index)
{
    return SLAB_LIST_HEADER +
        (kSlabLists[list].y != 0u ? (kSlabLists[list].x + 1u) * generalBase - 1u - index : kSlabLists[list].x * generalBase + index);
}

// The pixel a thread of a dispatch over pixel list `list` takes, or false past the list's end. `slot` is the thread's cell of
// the group's 8 x 8.
bool SlabListPixel(uint pixelListDescriptor, uint list, uint generalBase, uint2 groupId, uint2 slot, out uint2 pixel)
{
    StructuredBuffer<uint> pixels = ResourceDescriptorHeap[pixelListDescriptor];
    const uint index = OrgDispatchLinearGroup(groupId) * SLAB_LIST_GROUP_PIXELS + slot.y * 8u + slot.x;
    pixel = uint2(0u, 0u);
    if (index >= pixels[list])
    {
        return false;
    }
    const uint packed = pixels[SlabListEntry(list, generalBase, index)];
    pixel = uint2(packed & 0xFFFFu, packed >> 16u);
    return true;
}

// The tile a group of a dispatch over a tile list takes, or false past the list's end. `firstTile` is where the list starts in
// Builtin::SlabTiles::TileList.
bool SlabListTile(uint pixelListDescriptor, uint tileListDescriptor, uint list, uint firstTile, uint2 groupId, out uint2 tile)
{
    StructuredBuffer<uint> lengths = ResourceDescriptorHeap[pixelListDescriptor];
    StructuredBuffer<uint> tiles = ResourceDescriptorHeap[tileListDescriptor];
    const uint index = OrgDispatchLinearGroup(groupId);
    tile = uint2(0u, 0u);
    if (index >= lengths[list])
    {
        return false;
    }
    const uint packed = tiles[firstTile + index];
    tile = uint2(packed & 0xFFFFu, packed >> 16u);
    return true;
}

#endif // SLAB_PIXEL_LISTS_HLSLI
