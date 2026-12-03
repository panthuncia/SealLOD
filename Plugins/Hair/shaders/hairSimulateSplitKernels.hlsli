#ifndef HAIR_SIMULATE_SPLIT_KERNELS_HLSLI
#define HAIR_SIMULATE_SPLIT_KERNELS_HLSLI

// Step S15a: the split kernels (hairSimulateSplit.hlsli's phases). Each takes a HairSimGroup row as the team kernel does (HAIR_TEAM_THREADS
// threads, 64 guides); every one but the frame start's loads the group's record into group memory first and stores what the parts change
// after. The CPU records (HairExtension.cpp, HairSimulatePass), a UAV barrier after each:
//   Clear (the rounds' arguments), BeginStart (the frame's start and every guide's first part's start, over every group),
//   then hair.sim split_rounds (adaptive) rounds r of: Solve and SolveSerial (part r's banded solves: the groups whose part takes the
//   cooperative solve, the others), Tail (part r's passes and end, then part r + 1's start), each over the groups listed for the round,
//   then Finish (the parts left after the rounds, in one kernel), then End (the frame's end, every group).
// The rounds' group lists and dispatch arguments are built on the GPU: a group with a part to take appends itself to the next round's
// list (Hair.SplitLists) and its indirect arguments (Hair.SplitArgs0 / 1 by the round's parity: the CPU turns one buffer to arguments
// while the other is written).

// A group of no more threads than guides (the serial solve's; and any kernel compiled with HAIR_TEAM_THREADS 64) takes every field of its
// guide on its thread.
#define HAIR_SPLIT_NARROW (HAIR_TEAM_THREADS <= HAIR_TEAM_GUIDES)
#define HAIR_SPLIT_KIND_TAIL 0u
#define HAIR_SPLIT_KIND_SOLVE 1u
#define HAIR_SPLIT_KIND_SERIAL 2u

// The dispatch's group: the round's list's entry (HAIR_SPLIT_ROUND's parity) of the kernel's kind.
uint3 HairSplitListed(uint kind, uint3 groupId)
{
    RWStructuredBuffer<uint> lists = ResourceDescriptorHeap[HAIR_SPLIT_LISTS];
    return uint3(lists[(kind * 2u + (HAIR_SPLIT_ROUND & 1u)) * HAIR_SPLIT_LIST_CAPACITY + groupId.x], 0u, 0u);
}

// The group into a round's list of a kind and its dispatch's group count (one thread of the group).
void HairSplitAppend(uint kind, uint round, uint group)
{
    RWStructuredBuffer<uint> args = ResourceDescriptorHeap[(round & 1u) != 0u ? HAIR_SPLIT_ARGS1 : HAIR_SPLIT_ARGS0];
    RWStructuredBuffer<uint> lists = ResourceDescriptorHeap[HAIR_SPLIT_LISTS];
    uint k;
    InterlockedAdd(args[round * HAIR_SPLIT_ARGS_BLOCK + kind * 3u], 1u, k);
    lists[(kind * 2u + (round & 1u)) * HAIR_SPLIT_LIST_CAPACITY + k] = group;
}

// A group whose part `round` has started (HairSplitPartStart true) into the round's lists: its tail, and its solve's kind (the cooperative
// solve for a part of few guides or of long ones: HairSplitPartSolve's rule).
void HairSplitList(uint round, uint group, uint groupIndex)
{
    if (groupIndex == 0u)
    {
        HairSplitAppend(HAIR_SPLIT_KIND_TAIL, round, group);
        const bool together = gsT_ListCount <= HAIR_TEAM_COOPERATIVE || gsT_Stride >= HAIR_TEAM_SOLVE_LONG;
        HairSplitAppend(together ? HAIR_SPLIT_KIND_SOLVE : HAIR_SPLIT_KIND_SERIAL, round, group);
    }
}

// The thread's state row, the group's colliders and the group's record (every thread; ends with a barrier).
void HairSplitEnter(uint3 groupId, uint groupIndex, bool narrow)
{
    g_SplitRow = groupIndex < HAIR_TEAM_GUIDES ? groupId.x * HAIR_TEAM_GUIDES + groupIndex : HAIR_SPLIT_TRASH;
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    const HairInstanceGPU instance = instances[simGroups[HAIR_SIM_GROUP_FIRST + groupId.x].instanceIndex];
    g_HairScratchShift = instance.simScratchBase - instance.guidePointBase;
    g_HairFieldFaces = (simFrame[0].testFlags & HAIR_SIM_TEST_FIELD_FACES) != 0u;
    g_HairDragInSolve = false;
    HairSplitLoadGroup(groupId.x, groupIndex, true, narrow);
    HairLoadGroupColliders(instance, groupIndex); // (its barriers order the group record's loads too)
    AllMemoryBarrierWithGroupSync();
}

void HairSplitLeave(uint3 groupId, uint groupIndex, bool done, bool narrow)
{
    AllMemoryBarrierWithGroupSync();
    HairSplitStoreGroup(groupId.x, groupIndex, false, done, narrow);
}

// The rounds' dispatch arguments to zero groups (one group; before BeginStart).
[shader("compute")]
[numthreads(64, 1, 1)]
void HairSimulateSplitClearCS(uint groupIndex : SV_GroupIndex)
{
    RWStructuredBuffer<uint> args0 = ResourceDescriptorHeap[HAIR_SPLIT_ARGS0];
    RWStructuredBuffer<uint> args1 = ResourceDescriptorHeap[HAIR_SPLIT_ARGS1];
    for (uint w = groupIndex; w < HAIR_SPLIT_ARGS_WORDS; w += 64u)
    {
        const uint value = (w % 3u) == 0u ? 0u : 1u; // (x, y, z of each command)
        args0[w] = value;
        args1[w] = value;
    }
}

// The frame's start (HairTeamBegin) for each guide, then its first part's start; the group into round 0's lists.
[shader("compute")]
[numthreads(HAIR_TEAM_THREADS, 1, 1)]
void HairSimulateSplitBeginStartCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    g_SplitRow = groupIndex < HAIR_TEAM_GUIDES ? groupId.x * HAIR_TEAM_GUIDES + groupIndex : HAIR_SPLIT_TRASH;
    HairSplitClearThread(); // (the team kernel's statics start at zero)
    if (groupIndex < HAIR_TEAM_GUIDES)
    {
        gsT_Flags[groupIndex] = 0u;
    }
    if (groupIndex == 0u)
    {
        gsT_ListCount = 0u;
        gsT_Stride = 0u;
        gsT_Word[0] = 0u;
        gsT_Word[1] = 0u;
        gsT_Word[2] = 0u;
        gsT_Word[3] = 0u;
    }
    HairTeamPreGather(groupId, groupIndex); // step S16b
    const bool live = HairTeamBegin(groupId, groupIndex);
    if (groupIndex < HAIR_TEAM_GUIDES)
    {
        t_live = live ? 1u : 0u;
        t_running = live && t_substepCount != 0u ? 1u : 0u;
    }
    {
        StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
        StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
        StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
        const HairInstanceGPU instance = instances[simGroups[HAIR_SIM_GROUP_FIRST + groupId.x].instanceIndex];
        g_HairScratchShift = instance.simScratchBase - instance.guidePointBase;
        g_HairFieldFaces = (simFrame[0].testFlags & HAIR_SIM_TEST_FIELD_FACES) != 0u;
        g_HairDragInSolve = false;
    }
    AllMemoryBarrierWithGroupSync();
    const bool parts = HairSplitPartStart(groupId, groupIndex);
    AllMemoryBarrierWithGroupSync();
    HairSplitStoreGroup(groupId.x, groupIndex, true, !parts, HAIR_SPLIT_NARROW);
    if (parts)
    {
        HairSplitList(0u, groupId.x, groupIndex);
    }
}

// Part r's cooperative solve, for the groups whose part takes it.
[shader("compute")]
[numthreads(HAIR_TEAM_THREADS, 1, 1)]
void HairSimulateSplitSolveCS(uint3 dispatchId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint3 groupId = HairSplitListed(HAIR_SPLIT_KIND_SOLVE, dispatchId);
    HairSplitEnter(groupId, groupIndex, HAIR_SPLIT_NARROW);
    HairSplitPartSolve(groupId, groupIndex, 1u);
    HairSplitLeave(groupId, groupIndex, false, HAIR_SPLIT_NARROW);
}

// Part r's serial solve on each guide's thread, for the others: 64 threads a group (no lanes beside the guides').
[shader("compute")]
[numthreads(HAIR_TEAM_GUIDES, 1, 1)]
void HairSimulateSplitSolveSerialCS(uint3 dispatchId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint3 groupId = HairSplitListed(HAIR_SPLIT_KIND_SERIAL, dispatchId);
    HairSplitEnter(groupId, groupIndex, true);
    HairSplitPartSolve(groupId, groupIndex, 2u);
    HairSplitLeave(groupId, groupIndex, false, true);
}

// Part r's collision and stretch passes and its end, then part r + 1's start; the group into round r + 1's lists when it has one.
[shader("compute")]
[numthreads(HAIR_TEAM_THREADS, 1, 1)]
void HairSimulateSplitTailCS(uint3 dispatchId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint3 groupId = HairSplitListed(HAIR_SPLIT_KIND_TAIL, dispatchId);
    HairSplitEnter(groupId, groupIndex, HAIR_SPLIT_NARROW);
    HairSplitPartPasses(groupId, groupIndex);
    HairSplitPartEnd(groupId, groupIndex);
    const bool parts = HairSplitPartStart(groupId, groupIndex);
    HairSplitLeave(groupId, groupIndex, !parts, HAIR_SPLIT_NARROW);
    if (parts)
    {
        HairSplitList(HAIR_SPLIT_ROUND + 1u, groupId.x, groupIndex);
    }
}

// The parts left after the rounds (the groups listed for round HAIR_SPLIT_ROUND, their part started), in one kernel: the team kernel's loop
// on the split state.
[shader("compute")]
[numthreads(HAIR_TEAM_THREADS, 1, 1)]
void HairSimulateSplitFinishCS(uint3 dispatchId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint3 groupId = HairSplitListed(HAIR_SPLIT_KIND_TAIL, dispatchId);
    HairSplitEnter(groupId, groupIndex, HAIR_SPLIT_NARROW);
    if (groupIndex == 0u)
    {
        RWStructuredBuffer<uint> parts = ResourceDescriptorHeap[HAIR_SPLIT_PARTS];
        InterlockedAdd(parts[1], 1u); // (a group the rounds left parts to)
    }
    for (;;)
    {
        HairSplitPartSolve(groupId, groupIndex, 3u);
        HairSplitPartPasses(groupId, groupIndex);
        HairSplitPartEnd(groupId, groupIndex);
        if (!HairSplitPartStart(groupId, groupIndex))
        {
            break;
        }
    }
    HairSplitLeave(groupId, groupIndex, true, HAIR_SPLIT_NARROW);
}

// The frame's end (HairTeamEnd) of each guide that took the frame, every group.
[shader("compute")]
[numthreads(HAIR_TEAM_THREADS, 1, 1)]
void HairSimulateSplitEndCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSplitEnter(groupId, groupIndex, HAIR_SPLIT_NARROW);
    if (groupIndex < HAIR_TEAM_GUIDES && t_live != 0u)
    {
        RWStructuredBuffer<uint> parts = ResourceDescriptorHeap[HAIR_SPLIT_PARTS];
        InterlockedMax(parts[0], t_substep); // (the parts the guide took: the CPU's adaptive rounds)
        HairTeamEnd(groupId, groupIndex);
    }
}

#endif // HAIR_SIMULATE_SPLIT_KERNELS_HLSLI
