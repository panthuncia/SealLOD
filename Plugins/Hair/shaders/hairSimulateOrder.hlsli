#ifndef HAIR_SIMULATE_ORDER_HLSLI
#define HAIR_SIMULATE_ORDER_HLSLI

// Step S16c (docs/hair.md, "The team kernel"; hair.sim team_order): the team kernel's guides sorted into its groups by expected cost. A
// group runs at its slowest guide, so guides of like cost belong together and the groups of cheap guides end early: each guide's thread
// stores the serial work it took this frame (HairTeamStoreCost; 0 for a guide that took no frame), and before the next frame's team kernel
// HairSimulateSortCS sorts every instance's guides by it, costliest first, into the slots of the instance's groups (a stable counting sort
// on quarter-octave buckets, so the order is deterministic); a group's slot k then takes guide HairTeamRank(...) instead of firstRank + k.
// Only which slot of which group takes a guide changes: one instance a group, and every structure by rank (ranges, levels, covers, the
// grid's splat and gather, metrics) as before.

#define HAIR_SIM_ORDER UintRootConstant47 // RWStructuredBuffer<uint> Hair.SimOrder (HAIR_ORDER_*)
#define HAIR_TEAM_ORDER_GUIDES (((HAIR_TEAM_CONTROL >> 18u) & 1u) != 0u)
// A guide's cost (by rank) and the rank a slot takes (by slot), side by side from its instance's guidePointBase (rows only the instance holds).
#define HAIR_ORDER_COST_AT(instance, rank) (2u * ((instance).guidePointBase + (rank)))
#define HAIR_ORDER_RANK_AT(instance, slot) (2u * ((instance).guidePointBase + (slot)) + 1u)

#ifndef HAIR_TEAM_GUIDES
#define HAIR_TEAM_GUIDES 64u // (hairSimulateTeam.hlsli's)
#endif
#define HAIR_ORDER_THREADS 256u
#define HAIR_ORDER_MAX_WAVES 16u // (waves of 16 lanes or more)

uint HairOrderBucket(uint cost)
{
    if (cost == 0u)
    {
        return 0u;
    }
    const int quarterOctaves = (int)(asuint((float)max(cost, HAIR_ORDER_COST_FLOOR)) >> 21u) - (int)(asuint((float)HAIR_ORDER_COST_FLOOR) >> 21u);
    return (uint)clamp(quarterOctaves + 1, 1, (int)HAIR_ORDER_BUCKETS - 1);
}

// The guide group slot (firstRank + groupIndex) takes.
uint HairTeamRank(HairInstanceGPU instance, HairSimGroup simGroup, uint groupIndex)
{
    const uint slot = simGroup.firstRank + groupIndex;
    if (!HAIR_TEAM_ORDER_GUIDES || groupIndex >= HAIR_TEAM_GUIDES || groupIndex >= simGroup.count || instance.guidePointBase == HAIR_INVALID_INDEX)
    {
        return slot;
    }
    RWStructuredBuffer<uint> order = ResourceDescriptorHeap[HAIR_SIM_ORDER];
    return order[HAIR_ORDER_RANK_AT(instance, slot)];
}

// The guide's work this frame, the next frame's sort key.
void HairTeamStoreCost(HairInstanceGPU instance, uint rank, uint cost)
{
    if (HAIR_TEAM_ORDER_GUIDES && instance.guidePointBase != HAIR_INVALID_INDEX && rank < instance.guideCount)
    {
        RWStructuredBuffer<uint> order = ResourceDescriptorHeap[HAIR_SIM_ORDER];
        order[HAIR_ORDER_COST_AT(instance, rank)] = cost;
    }
}

// Each instance's guides into its groups' slots, by the group of the instance's first row (the others leave): a stable counting sort,
// costliest bucket first, over the group's threads. A histogram and the buckets' starts, then the guides in chunks of HAIR_ORDER_THREADS in
// rank order, each placed after the guides of its bucket in earlier chunks, earlier waves (gsO_Wave) and earlier lanes of its wave (WaveMatch).
groupshared uint gsO_Count[HAIR_ORDER_BUCKETS];
groupshared uint gsO_Next[HAIR_ORDER_BUCKETS];
groupshared uint gsO_Wave[HAIR_ORDER_MAX_WAVES * HAIR_ORDER_BUCKETS];

[shader("compute")]
[numthreads(HAIR_ORDER_THREADS, 1, 1)]
void HairSimulateSortCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    RWStructuredBuffer<uint> order = ResourceDescriptorHeap[HAIR_SIM_ORDER];
    const HairSimGroup simGroup = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    const HairInstanceGPU instance = instances[simGroup.instanceIndex];
    if (simGroup.firstRank != 0u || instance.guidePointBase == HAIR_INVALID_INDEX)
    {
        return;
    }
    const uint n = min(simGroup.guides, instance.guideCount);
    if (groupIndex < HAIR_ORDER_BUCKETS)
    {
        gsO_Count[groupIndex] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint rank = groupIndex; rank < n; rank += HAIR_ORDER_THREADS)
    {
        InterlockedAdd(gsO_Count[HairOrderBucket(order[HAIR_ORDER_COST_AT(instance, rank)])], 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    if (groupIndex == 0u)
    {
        uint start = 0u;
        for (int bucket = (int)HAIR_ORDER_BUCKETS - 1; bucket >= 0; --bucket)
        {
            gsO_Next[bucket] = start;
            start += gsO_Count[bucket];
        }
    }
    const uint lanes = WaveGetLaneCount();
    const uint wave = groupIndex / lanes;
    const uint waves = HAIR_ORDER_THREADS / lanes;
    for (uint chunk = 0u; chunk < n; chunk += HAIR_ORDER_THREADS)
    {
        for (uint k = groupIndex; k < HAIR_ORDER_MAX_WAVES * HAIR_ORDER_BUCKETS; k += HAIR_ORDER_THREADS)
        {
            gsO_Wave[k] = 0u;
        }
        GroupMemoryBarrierWithGroupSync();
        const uint rank = chunk + groupIndex;
        const bool valid = rank < n;
        const uint key = valid ? HairOrderBucket(order[HAIR_ORDER_COST_AT(instance, rank)]) : HAIR_ORDER_BUCKETS;
        const uint4 same = WaveMatch(key);
        const uint below = WaveMultiPrefixCountBits(true, same);
        if (valid && below == 0u)
        {
            gsO_Wave[wave * HAIR_ORDER_BUCKETS + key] = countbits(same.x) + countbits(same.y) + countbits(same.z) + countbits(same.w);
        }
        GroupMemoryBarrierWithGroupSync();
        if (valid)
        {
            uint slot = gsO_Next[key] + below;
            for (uint w = 0u; w < wave; ++w)
            {
                slot += gsO_Wave[w * HAIR_ORDER_BUCKETS + key];
            }
            order[HAIR_ORDER_RANK_AT(instance, slot)] = rank;
        }
        GroupMemoryBarrierWithGroupSync();
        if (groupIndex < HAIR_ORDER_BUCKETS)
        {
            uint taken = 0u;
            for (uint w = 0u; w < waves; ++w)
            {
                taken += gsO_Wave[w * HAIR_ORDER_BUCKETS + groupIndex];
            }
            gsO_Next[groupIndex] += taken;
        }
        GroupMemoryBarrierWithGroupSync(); // (before the next chunk clears gsO_Wave)
    }
}

#endif // HAIR_SIMULATE_ORDER_HLSLI
