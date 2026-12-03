#ifndef HAIR_SIMULATE_SPLIT_STATE_HLSLI
#define HAIR_SIMULATE_SPLIT_STATE_HLSLI

// Step S15a (docs/hair.md, "The split kernels"): what the team kernel keeps between its phases, in memory, so that each phase can be its
// own kernel. Included by hairSimulateTeam.hlsli in place of its t_ statics when HAIR_SIM_SPLIT is defined.
//
// A guide's thread state (the t_ statics) is a row of Hair.SplitThreads, the same names as macros on its fields, so the team kernel's text
// reads and writes memory unchanged; a thread past the group's 64 guides has the trash row (HAIR_SPLIT_TRASH), which it never reads for
// anything it uses (as the team kernel's threads past 64 never use their statics). The group's per-guide group memory (gsT_*) and its
// few group-wide words are a record of Hair.SplitGroups (HAIR_SPLIT_GROUP_WORDS uints, a field's 64 guides together), loaded into group
// memory as each kernel starts and stored as it ends.
// A guide's thread state, one field after another (field f of row r is word f * HAIR_SPLIT_ROWS + r of Hair.SplitThreads, read as uint
// or float; the two float3 fields are Hair.SplitThreads3's rows f * HAIR_SPLIT_ROWS + r), so a wave's guides read a field together.
// Fields after substep are the team kernel's locals that cross the split kernels: the guide took the frame (HairTeamBegin), it has parts
// left, it steps this part (not taken back by the forecast), and the tick its part ends at.
static uint g_SplitRow = 0u; // the thread's row

RWStructuredBuffer<uint> HairSplitThreadsU()
{
    RWStructuredBuffer<uint> words = ResourceDescriptorHeap[HAIR_SPLIT_THREADS];
    return words;
}

RWStructuredBuffer<float> HairSplitThreadsF()
{
    RWStructuredBuffer<float> words = ResourceDescriptorHeap[HAIR_SPLIT_THREADS];
    return words;
}

RWStructuredBuffer<float3> HairSplitThreads3()
{
    RWStructuredBuffer<float3> rows = ResourceDescriptorHeap[HAIR_SPLIT_THREADS3];
    return rows;
}

RWStructuredBuffer<uint> HairSplitGroupsOf()
{
    RWStructuredBuffer<uint> words = ResourceDescriptorHeap[HAIR_SPLIT_GROUPS];
    return words;
}

#define t_pointCount HairSplitThreadsU()[0u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_base HairSplitThreadsU()[1u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_restBase HairSplitThreadsU()[2u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_airTakenSteps HairSplitThreadsF()[3u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_advance HairSplitThreadsU()[4u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_colliderTravel HairSplitThreadsF()[5u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_askedSubsteps HairSplitThreadsU()[6u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_substepCount HairSplitThreadsU()[7u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_slide HairSplitThreadsF()[8u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_substepSeconds HairSplitThreadsF()[9u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_drag HairSplitThreadsF()[10u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_dragShare HairSplitThreadsF()[11u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_alongDragShare HairSplitThreadsF()[12u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_stretchCompliance HairSplitThreadsF()[13u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_carried HairSplitThreadsF()[14u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_frictionSolve HairSplitThreadsU()[15u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_stretchReleases HairSplitThreadsU()[16u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_frictionOvershoots HairSplitThreadsU()[17u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_contactReleases HairSplitThreadsU()[18u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_contactResolves HairSplitThreadsU()[19u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_contactAdmissions HairSplitThreadsU()[20u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_twistIterations HairSplitThreadsU()[21u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_twistResidual HairSplitThreadsF()[22u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_workSolves HairSplitThreadsU()[23u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_workPasses HairSplitThreadsU()[24u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_workBound HairSplitThreadsU()[25u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_workEnergy HairSplitThreadsU()[26u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_workSweeps HairSplitThreadsU()[27u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_substepStrainMax HairSplitThreadsF()[28u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_stretchRaised HairSplitThreadsU()[29u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_stretchShortened HairSplitThreadsU()[30u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_stretchDiscarded HairSplitThreadsU()[31u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_guarded HairSplitThreadsU()[32u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_tickTotal HairSplitThreadsU()[33u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_guardFrameSeconds HairSplitThreadsF()[34u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_tick HairSplitThreadsU()[35u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_ticks HairSplitThreadsU()[36u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_slideSaved HairSplitThreadsF()[37u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_airTakenSaved HairSplitThreadsF()[38u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_guardSubsteps HairSplitThreadsU()[39u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_guardSplits HairSplitThreadsU()[40u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_guardRetries HairSplitThreadsU()[41u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_guardExtraPasses HairSplitThreadsU()[42u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_guardCapped HairSplitThreadsU()[43u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_guardFutile HairSplitThreadsU()[44u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_guardSqueezed HairSplitThreadsU()[45u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_substep HairSplitThreadsU()[46u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_live HairSplitThreadsU()[47u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_running HairSplitThreadsU()[48u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_stepping HairSplitThreadsU()[49u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_tickEnd HairSplitThreadsU()[50u * HAIR_SPLIT_ROWS + g_SplitRow]
#define t_clampReaction HairSplitThreads3()[g_SplitRow]
#define t_gravityStep HairSplitThreads3()[HAIR_SPLIT_ROWS + g_SplitRow]
#define HAIR_SPLIT_THREAD_FIELDS HAIR_SPLIT_THREAD_WORDS

// The row's fields to zero (the team kernel's statics start at zero).
void HairSplitClearThread()
{
    for (uint f = 0u; f < HAIR_SPLIT_THREAD_FIELDS; ++f)
    {
        HairSplitThreadsU()[f * HAIR_SPLIT_ROWS + g_SplitRow] = 0u;
    }
    t_clampReaction = float3(0.0f, 0.0f, 0.0f);
    t_gravityStep = float3(0.0f, 0.0f, 0.0f);
}

// The group record's fields: a per-guide field f of slot s is word f * 64 + s; the group-wide words follow the guides'.
#define HAIR_SPLIT_F_BASE 0u
#define HAIR_SPLIT_F_COUNT 1u
#define HAIR_SPLIT_F_REST 2u
#define HAIR_SPLIT_F_MASK 3u
#define HAIR_SPLIT_F_UNMASKED 4u
#define HAIR_SPLIT_F_PINS 5u        // 2
#define HAIR_SPLIT_F_COVERED 7u     // 2
#define HAIR_SPLIT_F_COVER_PINS 9u  // 2
#define HAIR_SPLIT_F_SHIFT 11u      // 4
#define HAIR_SPLIT_F_FALLBACK 15u   // 4
#define HAIR_SPLIT_F_HEAD_START 19u // 3 (its w is 0)
#define HAIR_SPLIT_F_FRAME 22u      // the fields above are the frame's (HairTeamBegin writes them); the ones below change in the parts
#define HAIR_SPLIT_F_MATERIAL 22u   // 4
#define HAIR_SPLIT_F_FLAGS 26u
#define HAIR_SPLIT_F_PART 27u       // 4
#define HAIR_SPLIT_F_DRAG 31u       // 4
#define HAIR_SPLIT_F_POSE_R 35u     // 4
#define HAIR_SPLIT_F_POSE_T 39u     // 4
#define HAIR_SPLIT_F_ROOT 43u       // 4
#define HAIR_SPLIT_F_SPLIT 47u
#define HAIR_SPLIT_F_LAST_PASS 48u
#define HAIR_SPLIT_F_STRAIN 49u
#define HAIR_SPLIT_F_TRIAL 50u
#define HAIR_SPLIT_F_CLAMPED 51u
#define HAIR_SPLIT_F_TUNNELS 52u
#define HAIR_SPLIT_F_MISSES 53u
#define HAIR_SPLIT_F_CLOSEST 54u
#define HAIR_SPLIT_F_PENETRATION 55u // HAIR_SPLIT_GUIDE_FIELDS
#define HAIR_SPLIT_G (HAIR_SPLIT_GUIDE_FIELDS * HAIR_TEAM_GUIDES) // the group-wide words:
#define HAIR_SPLIT_G_ROD (HAIR_SPLIT_G + 0u)            // 4
#define HAIR_SPLIT_G_HEAD_START_R (HAIR_SPLIT_G + 4u)   // 4
#define HAIR_SPLIT_G_HEAD_END_R (HAIR_SPLIT_G + 8u)     // 4
#define HAIR_SPLIT_G_HEAD_END_T (HAIR_SPLIT_G + 12u)    // 4
#define HAIR_SPLIT_G_HEAD_START_SCALE (HAIR_SPLIT_G + 16u)
#define HAIR_SPLIT_G_HEAD_POSED (HAIR_SPLIT_G + 17u)
#define HAIR_SPLIT_G_LIST_COUNT (HAIR_SPLIT_G + 18u)
#define HAIR_SPLIT_G_STRIDE (HAIR_SPLIT_G + 19u)
#define HAIR_SPLIT_G_DONE (HAIR_SPLIT_G + 20u)          // no guide of the group has parts left (diagnostic: the lists decide)
#define HAIR_SPLIT_G_LIST (HAIR_SPLIT_G + 32u)          // HAIR_TEAM_GUIDES
#define HAIR_SPLIT_GROUP_WORDS HAIR_SPLIT_RECORD_WORDS(HAIR_TEAM_GUIDES)

uint4 HairSplitLoad4(RWStructuredBuffer<uint> words, uint at)
{
    return uint4(words[at], words[at + HAIR_TEAM_GUIDES], words[at + 2u * HAIR_TEAM_GUIDES], words[at + 3u * HAIR_TEAM_GUIDES]);
}

void HairSplitStore4(RWStructuredBuffer<uint> words, uint at, uint4 value)
{
    words[at] = value.x;
    words[at + HAIR_TEAM_GUIDES] = value.y;
    words[at + 2u * HAIR_TEAM_GUIDES] = value.z;
    words[at + 3u * HAIR_TEAM_GUIDES] = value.w;
}

// The group's record into group memory (every thread; the caller takes a barrier before using it). frame: also the frame's fields;
// narrow: a group of 64 threads (each takes its guide's every field).
void HairSplitLoadGroup(uint group, uint groupIndex, bool frame, bool narrow)
{
    RWStructuredBuffer<uint> words = HairSplitGroupsOf();
    const uint record = group * HAIR_SPLIT_GROUP_WORDS;
    const uint s = groupIndex & (HAIR_TEAM_GUIDES - 1u);
    const uint at = record + s;
    if (groupIndex < HAIR_TEAM_GUIDES)
    {
        if (frame)
        {
            gsT_Base[s] = words[at + HAIR_SPLIT_F_BASE * HAIR_TEAM_GUIDES];
            gsT_Count[s] = words[at + HAIR_SPLIT_F_COUNT * HAIR_TEAM_GUIDES];
            gsT_Rest[s] = words[at + HAIR_SPLIT_F_REST * HAIR_TEAM_GUIDES];
            gsT_Mask[s] = words[at + HAIR_SPLIT_F_MASK * HAIR_TEAM_GUIDES];
            gsT_Unmasked[s] = words[at + HAIR_SPLIT_F_UNMASKED * HAIR_TEAM_GUIDES];
            gsT_Pins[s] = uint2(words[at + HAIR_SPLIT_F_PINS * HAIR_TEAM_GUIDES], words[at + (HAIR_SPLIT_F_PINS + 1u) * HAIR_TEAM_GUIDES]);
            gsT_Covered[s] = uint2(words[at + HAIR_SPLIT_F_COVERED * HAIR_TEAM_GUIDES], words[at + (HAIR_SPLIT_F_COVERED + 1u) * HAIR_TEAM_GUIDES]);
            gsT_CoverPins[s] = uint2(words[at + HAIR_SPLIT_F_COVER_PINS * HAIR_TEAM_GUIDES], words[at + (HAIR_SPLIT_F_COVER_PINS + 1u) * HAIR_TEAM_GUIDES]);
            gsT_Shift[s] = asfloat(HairSplitLoad4(words, at + HAIR_SPLIT_F_SHIFT * HAIR_TEAM_GUIDES));
            gsT_Fallback[s] = asfloat(HairSplitLoad4(words, at + HAIR_SPLIT_F_FALLBACK * HAIR_TEAM_GUIDES));
            gsT_HeadStart[s] = float4(asfloat(words[at + HAIR_SPLIT_F_HEAD_START * HAIR_TEAM_GUIDES]),
                asfloat(words[at + (HAIR_SPLIT_F_HEAD_START + 1u) * HAIR_TEAM_GUIDES]), asfloat(words[at + (HAIR_SPLIT_F_HEAD_START + 2u) * HAIR_TEAM_GUIDES]), 0.0f);
        }
        gsT_Material[s] = asfloat(HairSplitLoad4(words, at + HAIR_SPLIT_F_MATERIAL * HAIR_TEAM_GUIDES));
        gsT_Flags[s] = words[at + HAIR_SPLIT_F_FLAGS * HAIR_TEAM_GUIDES];
        gsT_Part[s] = asfloat(HairSplitLoad4(words, at + HAIR_SPLIT_F_PART * HAIR_TEAM_GUIDES));
        gsT_Drag[s] = asfloat(HairSplitLoad4(words, at + HAIR_SPLIT_F_DRAG * HAIR_TEAM_GUIDES));
        gsT_List[s] = words[record + HAIR_SPLIT_G_LIST + s];
    }
    if (groupIndex >= HAIR_TEAM_GUIDES || narrow)
    {
        gsT_PoseR[s] = asfloat(HairSplitLoad4(words, at + HAIR_SPLIT_F_POSE_R * HAIR_TEAM_GUIDES));
        gsT_PoseT[s] = asfloat(HairSplitLoad4(words, at + HAIR_SPLIT_F_POSE_T * HAIR_TEAM_GUIDES));
        gsT_Root[s] = asfloat(HairSplitLoad4(words, at + HAIR_SPLIT_F_ROOT * HAIR_TEAM_GUIDES));
        gsT_Split[s] = words[at + HAIR_SPLIT_F_SPLIT * HAIR_TEAM_GUIDES];
        gsT_LastPass[s] = words[at + HAIR_SPLIT_F_LAST_PASS * HAIR_TEAM_GUIDES];
        gsT_Strain[s] = words[at + HAIR_SPLIT_F_STRAIN * HAIR_TEAM_GUIDES];
        gsT_Trial[s] = asfloat(words[at + HAIR_SPLIT_F_TRIAL * HAIR_TEAM_GUIDES]);
        gsT_Clamped[s] = words[at + HAIR_SPLIT_F_CLAMPED * HAIR_TEAM_GUIDES];
        gsT_Tunnels[s] = words[at + HAIR_SPLIT_F_TUNNELS * HAIR_TEAM_GUIDES];
        gsT_Misses[s] = words[at + HAIR_SPLIT_F_MISSES * HAIR_TEAM_GUIDES];
        gsT_Closest[s] = words[at + HAIR_SPLIT_F_CLOSEST * HAIR_TEAM_GUIDES];
        gsT_Penetration[s] = words[at + HAIR_SPLIT_F_PENETRATION * HAIR_TEAM_GUIDES];
        if (s == 0u)
        {
            gsT_Rod = asfloat(uint4(words[record + HAIR_SPLIT_G_ROD], words[record + HAIR_SPLIT_G_ROD + 1u], words[record + HAIR_SPLIT_G_ROD + 2u],
                words[record + HAIR_SPLIT_G_ROD + 3u]));
            gsT_HeadStartR = asfloat(uint4(words[record + HAIR_SPLIT_G_HEAD_START_R], words[record + HAIR_SPLIT_G_HEAD_START_R + 1u],
                words[record + HAIR_SPLIT_G_HEAD_START_R + 2u], words[record + HAIR_SPLIT_G_HEAD_START_R + 3u]));
            gsT_HeadEndR = asfloat(uint4(words[record + HAIR_SPLIT_G_HEAD_END_R], words[record + HAIR_SPLIT_G_HEAD_END_R + 1u],
                words[record + HAIR_SPLIT_G_HEAD_END_R + 2u], words[record + HAIR_SPLIT_G_HEAD_END_R + 3u]));
            gsT_HeadEndT = asfloat(uint4(words[record + HAIR_SPLIT_G_HEAD_END_T], words[record + HAIR_SPLIT_G_HEAD_END_T + 1u],
                words[record + HAIR_SPLIT_G_HEAD_END_T + 2u], words[record + HAIR_SPLIT_G_HEAD_END_T + 3u]));
            gsT_HeadStartScale = asfloat(words[record + HAIR_SPLIT_G_HEAD_START_SCALE]);
            gsT_HeadPosed = words[record + HAIR_SPLIT_G_HEAD_POSED];
            gsT_ListCount = words[record + HAIR_SPLIT_G_LIST_COUNT];
            gsT_Stride = words[record + HAIR_SPLIT_G_STRIDE];
        }
    }
    if (groupIndex == 0u)
    {
        gsT_Word[0] = 0u;
        gsT_Word[1] = 0u;
        gsT_Word[2] = 0u;
        gsT_Word[3] = 0u;
    }
}

// Group memory into the group's record (every thread, after a barrier). frame: also the frame's fields (the frame start's kernel);
// narrow as HairSplitLoadGroup.
void HairSplitStoreGroup(uint group, uint groupIndex, bool frame, bool done, bool narrow)
{
    RWStructuredBuffer<uint> words = HairSplitGroupsOf();
    const uint record = group * HAIR_SPLIT_GROUP_WORDS;
    const uint s = groupIndex & (HAIR_TEAM_GUIDES - 1u);
    const uint at = record + s;
    if (groupIndex < HAIR_TEAM_GUIDES)
    {
        if (frame)
        {
            words[at + HAIR_SPLIT_F_BASE * HAIR_TEAM_GUIDES] = gsT_Base[s];
            words[at + HAIR_SPLIT_F_COUNT * HAIR_TEAM_GUIDES] = gsT_Count[s];
            words[at + HAIR_SPLIT_F_REST * HAIR_TEAM_GUIDES] = gsT_Rest[s];
            words[at + HAIR_SPLIT_F_MASK * HAIR_TEAM_GUIDES] = gsT_Mask[s];
            words[at + HAIR_SPLIT_F_UNMASKED * HAIR_TEAM_GUIDES] = gsT_Unmasked[s];
            words[at + HAIR_SPLIT_F_PINS * HAIR_TEAM_GUIDES] = gsT_Pins[s].x;
            words[at + (HAIR_SPLIT_F_PINS + 1u) * HAIR_TEAM_GUIDES] = gsT_Pins[s].y;
            words[at + HAIR_SPLIT_F_COVERED * HAIR_TEAM_GUIDES] = gsT_Covered[s].x;
            words[at + (HAIR_SPLIT_F_COVERED + 1u) * HAIR_TEAM_GUIDES] = gsT_Covered[s].y;
            words[at + HAIR_SPLIT_F_COVER_PINS * HAIR_TEAM_GUIDES] = gsT_CoverPins[s].x;
            words[at + (HAIR_SPLIT_F_COVER_PINS + 1u) * HAIR_TEAM_GUIDES] = gsT_CoverPins[s].y;
            HairSplitStore4(words, at + HAIR_SPLIT_F_SHIFT * HAIR_TEAM_GUIDES, asuint(gsT_Shift[s]));
            HairSplitStore4(words, at + HAIR_SPLIT_F_FALLBACK * HAIR_TEAM_GUIDES, asuint(gsT_Fallback[s]));
            words[at + HAIR_SPLIT_F_HEAD_START * HAIR_TEAM_GUIDES] = asuint(gsT_HeadStart[s].x);
            words[at + (HAIR_SPLIT_F_HEAD_START + 1u) * HAIR_TEAM_GUIDES] = asuint(gsT_HeadStart[s].y);
            words[at + (HAIR_SPLIT_F_HEAD_START + 2u) * HAIR_TEAM_GUIDES] = asuint(gsT_HeadStart[s].z);
        }
        HairSplitStore4(words, at + HAIR_SPLIT_F_MATERIAL * HAIR_TEAM_GUIDES, asuint(gsT_Material[s]));
        words[at + HAIR_SPLIT_F_FLAGS * HAIR_TEAM_GUIDES] = gsT_Flags[s];
        HairSplitStore4(words, at + HAIR_SPLIT_F_PART * HAIR_TEAM_GUIDES, asuint(gsT_Part[s]));
        HairSplitStore4(words, at + HAIR_SPLIT_F_DRAG * HAIR_TEAM_GUIDES, asuint(gsT_Drag[s]));
        words[record + HAIR_SPLIT_G_LIST + s] = gsT_List[s];
    }
    if (groupIndex >= HAIR_TEAM_GUIDES || narrow)
    {
        HairSplitStore4(words, at + HAIR_SPLIT_F_POSE_R * HAIR_TEAM_GUIDES, asuint(gsT_PoseR[s]));
        HairSplitStore4(words, at + HAIR_SPLIT_F_POSE_T * HAIR_TEAM_GUIDES, asuint(gsT_PoseT[s]));
        HairSplitStore4(words, at + HAIR_SPLIT_F_ROOT * HAIR_TEAM_GUIDES, asuint(gsT_Root[s]));
        words[at + HAIR_SPLIT_F_SPLIT * HAIR_TEAM_GUIDES] = gsT_Split[s];
        words[at + HAIR_SPLIT_F_LAST_PASS * HAIR_TEAM_GUIDES] = gsT_LastPass[s];
        words[at + HAIR_SPLIT_F_STRAIN * HAIR_TEAM_GUIDES] = gsT_Strain[s];
        words[at + HAIR_SPLIT_F_TRIAL * HAIR_TEAM_GUIDES] = asuint(gsT_Trial[s]);
        words[at + HAIR_SPLIT_F_CLAMPED * HAIR_TEAM_GUIDES] = gsT_Clamped[s];
        words[at + HAIR_SPLIT_F_TUNNELS * HAIR_TEAM_GUIDES] = gsT_Tunnels[s];
        words[at + HAIR_SPLIT_F_MISSES * HAIR_TEAM_GUIDES] = gsT_Misses[s];
        words[at + HAIR_SPLIT_F_CLOSEST * HAIR_TEAM_GUIDES] = gsT_Closest[s];
        words[at + HAIR_SPLIT_F_PENETRATION * HAIR_TEAM_GUIDES] = gsT_Penetration[s];
        if (s == 0u)
        {
            if (frame)
            {
                const uint4 rod = asuint(gsT_Rod);
                words[record + HAIR_SPLIT_G_ROD] = rod.x;
                words[record + HAIR_SPLIT_G_ROD + 1u] = rod.y;
                words[record + HAIR_SPLIT_G_ROD + 2u] = rod.z;
                words[record + HAIR_SPLIT_G_ROD + 3u] = rod.w;
                const uint4 startR = asuint(gsT_HeadStartR);
                words[record + HAIR_SPLIT_G_HEAD_START_R] = startR.x;
                words[record + HAIR_SPLIT_G_HEAD_START_R + 1u] = startR.y;
                words[record + HAIR_SPLIT_G_HEAD_START_R + 2u] = startR.z;
                words[record + HAIR_SPLIT_G_HEAD_START_R + 3u] = startR.w;
                const uint4 endR = asuint(gsT_HeadEndR);
                words[record + HAIR_SPLIT_G_HEAD_END_R] = endR.x;
                words[record + HAIR_SPLIT_G_HEAD_END_R + 1u] = endR.y;
                words[record + HAIR_SPLIT_G_HEAD_END_R + 2u] = endR.z;
                words[record + HAIR_SPLIT_G_HEAD_END_R + 3u] = endR.w;
                const uint4 endT = asuint(gsT_HeadEndT);
                words[record + HAIR_SPLIT_G_HEAD_END_T] = endT.x;
                words[record + HAIR_SPLIT_G_HEAD_END_T + 1u] = endT.y;
                words[record + HAIR_SPLIT_G_HEAD_END_T + 2u] = endT.z;
                words[record + HAIR_SPLIT_G_HEAD_END_T + 3u] = endT.w;
                words[record + HAIR_SPLIT_G_HEAD_START_SCALE] = asuint(gsT_HeadStartScale);
                words[record + HAIR_SPLIT_G_HEAD_POSED] = gsT_HeadPosed;
            }
            words[record + HAIR_SPLIT_G_LIST_COUNT] = gsT_ListCount;
            words[record + HAIR_SPLIT_G_STRIDE] = gsT_Stride;
            words[record + HAIR_SPLIT_G_DONE] = done ? 1u : 0u;
        }
    }
}

#endif // HAIR_SIMULATE_SPLIT_STATE_HLSLI
