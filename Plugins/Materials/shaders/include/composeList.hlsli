#ifndef MATERIALS_COMPOSE_LIST_HLSLI
#define MATERIALS_COMPOSE_LIST_HLSLI

// The compose lists (Materials_Overhaul_Plan.md §7, OP7.6; MaterialEvaluation.h Stage::Compose): the pixels the Field compose
// visits (materialOverlayCompose.hlsl), so it runs over them alone rather than the render extent (Materials_Cutover.md W48).
// Read by their slots, Materials::Slot::Evaluation::<leaf> (materialClassification.hlsli).
//
//   Materials::Evaluation::ComposeList          MATERIALS_COMPOSE_LIST_COUNT regions of one uint per pixel of the extent, a pixel
//                                               packed x | y << 16
//   Materials::Evaluation::ComposeCommands      the field region's command (MaterialEvaluationIndirectArgs' layout:
//                                               4 constants, 3 dispatch arguments): constant 0 the region, constant 1 its count,
//                                               groups of MATERIALS_COMPOSE_LIST_GROUP
//   Materials::Evaluation::ComposeFormCommands  the form region's command, the same layout
//
// The classification appends the pixels its host lists to compose (the field region), the tree pass the pixels its form path
// takes (the form region). Each append counts its pixel and
// adds a group at every MATERIALS_COMPOSE_LIST_GROUP-th; the classification's Reset clears the commands each frame.

#define MATERIALS_COMPOSE_LIST_FIELD 0u
#define MATERIALS_COMPOSE_LIST_FORM 1u
#define MATERIALS_COMPOSE_LIST_COUNT 2u // MaterialEvaluation.h kComposeLists
#define MATERIALS_COMPOSE_LIST_GROUP 64u
#define MATERIALS_COMPOSE_COMMAND_WORDS 7u // kCommandStride / 4

uint MaterialsComposePackPixel(uint2 pixel) { return pixel.x | (pixel.y << 16); }
uint2 MaterialsComposeUnpackPixel(uint packed) { return uint2(packed & 0x7FFFu, (packed >> 16) & 0x7FFFu); }

// The regions' capacity: one entry per pixel of the extent.
uint MaterialsComposeListCapacity(RWStructuredBuffer<uint> list)
{
    uint elements;
    uint stride;
    list.GetDimensions(elements, stride);
    return elements / MATERIALS_COMPOSE_LIST_COUNT;
}

// A command, cleared: its region, no pixels, no groups.
void MaterialsComposeClearCommand(RWStructuredBuffer<uint> commands, uint command, uint region)
{
    const uint at = command * MATERIALS_COMPOSE_COMMAND_WORDS;
    commands[at + 0u] = region;
    commands[at + 1u] = 0u;
    commands[at + 2u] = 0u;
    commands[at + 3u] = 0u;
    commands[at + 4u] = 0u;
    commands[at + 5u] = 1u;
    commands[at + 6u] = 1u;
}

// Appends `entry` to `region`, counted by command `command` of `commands`. One atomic per wave.
void MaterialsComposeAppend(RWStructuredBuffer<uint> commands, uint command, uint region, uint entry)
{
    RWStructuredBuffer<uint> list = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Materials::Evaluation::ComposeList)];
    const uint capacity = MaterialsComposeListCapacity(list);
    const uint at = command * MATERIALS_COMPOSE_COMMAND_WORDS;
    const uint lanes = WaveActiveCountBits(true);
    const uint rank = WavePrefixCountBits(true);
    uint base = 0u;
    if (WaveIsFirstLane())
    {
        InterlockedAdd(commands[at + 1u], lanes, base);
    }
    const uint index = WaveReadLaneFirst(base) + rank;
    if (index >= capacity)
    {
        return;
    }
    list[region * capacity + index] = entry;
    if (index % MATERIALS_COMPOSE_LIST_GROUP == 0u)
    {
        InterlockedAdd(commands[at + 4u], 1u);
    }
}

#endif // MATERIALS_COMPOSE_LIST_HLSLI
