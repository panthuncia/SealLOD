#ifndef HAIR_SIMULATE_TEAM_HLSLI
#define HAIR_SIMULATE_TEAM_HLSLI

// Step S12d (docs/hair.md, "The team kernel"): the rod solver's frame with the lanes of a thread group working together on the points
// of the group's guides (hair.sim dispatch "team", HairSimulateRodTeamCS). A group is one HairSimGroup row (an instance, 64 guides
// by rank) with HAIR_TEAM_THREADS threads. Thread k < 64 is guide k's: it takes the frame's start and end as HairSimulate does (the
// same text, hairSimulateBegin.hlsli / hairSimulateEnd.hlsli) and keeps its guide's state between them in the t_ statics. The
// substeps run for every guide of the group at once, part by part (a guide's dyadic part of the guarded substep, or a plain
// substep): each phase whose work is per point (kept state, kinematic points and pins, integration, the guard's forecast and
// restore, shape pull and projection, frames carried, the collision passes, the strain measures) is a task list over the part's
// guides' points spread over all the group's threads, between group barriers. The sweeps along a guide (the banded solves and their
// re-solves, the stretch passes, the frames' update) run on the guide's thread as before, except in a part of few guides
// (HAIR_TEAM_COOPERATIVE): there each point's rows, contacts and terms are on its lane and only the scalar or block recurrences on the
// guide's thread (HairTeamSolve, the stretch block, HairTeamFramesStep); with team_parallel (step S13b, HAIR_TEAM_PARALLEL_*, off) the
// stretch passes and the frames' update of every part take no recurrence at all: each guide in one wave, its tridiagonal solved across
// the lanes (HairTeamCyclicSolve). Guides whose part count differs simply leave the list. The arithmetic of every point is HairSimulate's; only the order across points changes where
// that order does not matter. What the kernel does not cover is left to HairSimulateRodCS by the CPU (HairRuntime.cpp: traces,
// rigs, rod_stick, rod_friction_solve, rod_segment_contact, the physical drag, guide contacts).

#ifndef HAIR_TEAM_THREADS
#define HAIR_TEAM_THREADS 128u
#endif
#ifndef HAIR_TEAM_GUIDES // (step S15a: the split kernels' wide groups take 256 guides, 512 threads)
#define HAIR_TEAM_GUIDES 64u
#endif

// A guide's part (gsT_Flags).
#define HAIR_TEAM_RUN 1u       // takes this part
#define HAIR_TEAM_GUARDED 2u   // the guarded substep (its parts are dyadic shares of the frame)
#define HAIR_TEAM_LAST 4u      // the part ends the frame
#define HAIR_TEAM_FORECAST 8u  // the guard's forecast tests this part
#define HAIR_TEAM_RESTORE 16u  // the forecast took the part back
#define HAIR_TEAM_PASS 32u     // in the collision and stretch passes
#define HAIR_TEAM_STRETCH 64u  // takes this pass's stretch solve
#define HAIR_TEAM_BOUND 128u   // ... on the bounded path (its largest strain is above HAIR_ROD_STRETCH_BOUND_ABOVE)
#define HAIR_TEAM_MEASURE 256u // its largest |strain| is measured (HairTeamMeasure)
#define HAIR_TEAM_TRIAL 512u   // a bounded pass tries a share of its moves (HairTeamMeasure with them)
#define HAIR_TEAM_FRAMES 1024u // takes a step of the frames' update (HairTeamFramesStep)
#define HAIR_TEAM_SEARCH 2048u // ... and its line search (HairTeamFramesEnergy)
#define HAIR_TEAM_SOLVE 4096u  // takes this round's banded solve (HairTeamSolve)
#define HAIR_TEAM_LAST_SOLVE 8192u // ... its last of the substep (it keeps the contacts it has)
#define HAIR_TEAM_UNDO 16384u  // its solve's moves are taken back (it let go of contacts)
#define HAIR_TEAM_COLLIDED 32768u // step S16b (rod_stretch_skip): a collision pass moved one of its points
// The solve's points go in runs of a wave's lanes (HairTeamSolveTask), so that a point's rows and contact reach its neighbours by
// WaveReadLaneAt. HAIR_TEAM_WAVE lanes a wave (32: the solve's runs need it).
#define HAIR_TEAM_WAVE 32u
#define HAIR_TEAM_WAVES (HAIR_TEAM_THREADS / HAIR_TEAM_WAVE)
#define HAIR_TEAM_CHUNKS HAIR_TEAM_GUIDES
// The group's decisions (HairTeamAny).
#define HAIR_TEAM_ANY_FORECAST 1u
#define HAIR_TEAM_ANY_STEP 2u
#define HAIR_TEAM_ANY_RESTORE 4u
// Step S13a: the guide thread's scalar recurrences (the cooperative stretch passes' and frames' eliminations) read their terms this
// many points at a time, all reads of a batch made before its first step: one wait a batch, not one a point.
#define HAIR_TEAM_BATCH 8u
// Step S13c: a part whose longest guide has at least this many points takes the cooperative solve with any number of guides (curly
// 22, wcurly 13-14; combed and wstraight, 9, keep the guide thread's).
#define HAIR_TEAM_SOLVE_LONG 12u

// What the other threads need of a guide (written by the guide's thread).
groupshared uint gsT_Flags[HAIR_TEAM_GUIDES];
groupshared uint gsT_Base[HAIR_TEAM_GUIDES];
groupshared uint gsT_Count[HAIR_TEAM_GUIDES];
groupshared uint gsT_Rest[HAIR_TEAM_GUIDES];
groupshared uint gsT_Mask[HAIR_TEAM_GUIDES];
groupshared uint gsT_Unmasked[HAIR_TEAM_GUIDES];
groupshared uint gsT_LastPass[HAIR_TEAM_GUIDES];
groupshared uint2 gsT_Pins[HAIR_TEAM_GUIDES];
groupshared uint2 gsT_Covered[HAIR_TEAM_GUIDES];
groupshared uint2 gsT_CoverPins[HAIR_TEAM_GUIDES];
groupshared float4 gsT_Shift[HAIR_TEAM_GUIDES];     // root shift, its length
groupshared float4 gsT_Fallback[HAIR_TEAM_GUIDES];  // follow.basis[2], collision margin
groupshared float4 gsT_Material[HAIR_TEAM_GUIDES];  // static friction, kinetic friction
groupshared float4 gsT_HeadStart[HAIR_TEAM_GUIDES]; // headStart's translation (its rotation and scale are the instance's)
groupshared float4 gsT_Part[HAIR_TEAM_GUIDES];      // the part: frame share, previous frame share, substep divisor, substep seconds
groupshared float4 gsT_Drag[HAIR_TEAM_GUIDES];      // drag share, along drag share, carried, time
groupshared float4 gsT_PoseR[HAIR_TEAM_GUIDES];     // the part's head pose: rotation
groupshared float4 gsT_PoseT[HAIR_TEAM_GUIDES];     // ... translation, scale
groupshared float4 gsT_Root[HAIR_TEAM_GUIDES];      // the part's root rotation (substepRoot)
// What the threads count for a guide over the frame.
groupshared uint gsT_Clamped[HAIR_TEAM_GUIDES];
groupshared uint gsT_Tunnels[HAIR_TEAM_GUIDES];
groupshared uint gsT_Misses[HAIR_TEAM_GUIDES];
groupshared uint gsT_Closest[HAIR_TEAM_GUIDES];     // HairTeamOrdered
groupshared uint gsT_Penetration[HAIR_TEAM_GUIDES]; // asuint of a non-negative float
groupshared uint gsT_Split[HAIR_TEAM_GUIDES];
groupshared uint gsT_Strain[HAIR_TEAM_GUIDES];      // a measured largest |strain| (asuint)
groupshared float gsT_Trial[HAIR_TEAM_GUIDES];      // a bounded stretch pass's trial share, then the share it takes; the frames' search share
groupshared float gsT_Largest[HAIR_TEAM_GUIDES]; // step S13b: a guide's largest turn (HairTeamFramesStep in one wave)
groupshared float4 gsT_Rod;
// The solve: each guide's released contact normals (HairRodReleased::a and b, two uints each), and what its points' decisions count.
groupshared uint gsT_ReleasedA0[HAIR_TEAM_GUIDES];
groupshared uint gsT_ReleasedA1[HAIR_TEAM_GUIDES];
groupshared uint gsT_ReleasedB0[HAIR_TEAM_GUIDES];
groupshared uint gsT_ReleasedB1[HAIR_TEAM_GUIDES];
groupshared uint gsT_Releases[HAIR_TEAM_GUIDES];
groupshared uint gsT_Admissions[HAIR_TEAM_GUIDES];
groupshared uint gsT_Chunk[HAIR_TEAM_CHUNKS]; // the solving guides' slots (HairTeamSolveChunks)
groupshared uint gsT_ChunkCount;
// The part's collision work sorted by expected cost (HairTeamSort): a guide's slot (low 8 bits) and point, the costly points from the
// front (gsT_OrderFront of them), the cheap ones from the back.
#define HAIR_TEAM_ORDER 2048u
groupshared uint gsT_Order[HAIR_TEAM_ORDER];
groupshared uint gsT_OrderFront;
groupshared uint gsT_OrderBack;                         // the instance's rod: bend compliance at 1 cm, GJ / EI, force scale, entity scale
// The instance's head poses (every guide's thread writes the same values).
groupshared float4 gsT_HeadStartR;
groupshared float4 gsT_HeadEndR;
groupshared float4 gsT_HeadEndT; // translation, scale
groupshared float gsT_HeadStartScale;
groupshared uint gsT_HeadPosed;
// The part's guides (HairTeamList) and the group's decisions (HairTeamAny).
groupshared uint gsT_List[HAIR_TEAM_GUIDES];
groupshared uint gsT_ListCount;
groupshared uint gsT_Stride;
groupshared uint gsT_Word[4];
static uint t_word = 0u;
static float t_passStrainAfter = 1.0f; // step S16b (rod_stretch_skip): the guide's largest |strain| after its last serial stretch pass

// A float as a uint whose unsigned order is the float's (for InterlockedMin), and back.
uint HairTeamOrdered(float f)
{
    const uint u = asuint(f);
    return (u & 0x80000000u) != 0u ? ~u : u | 0x80000000u;
}
float HairTeamUnordered(uint u)
{
    return asfloat((u & 0x80000000u) != 0u ? u & 0x7FFFFFFFu : ~u);
}

// The OR of `bits` over the group's threads (a barrier: every thread calls it, in the same order).
uint HairTeamAny(uint bits, uint groupIndex)
{
    if (bits != 0u)
    {
        InterlockedOr(gsT_Word[t_word & 3u], bits);
    }
    if (groupIndex == 0u)
    {
        gsT_Word[(t_word + 2u) & 3u] = 0u;
    }
    AllMemoryBarrierWithGroupSync();
    const uint any = gsT_Word[t_word & 3u];
    ++t_word;
    return any;
}

// The guides taking this part, listed (any order), and the most points one has (two barriers).
void HairTeamList(bool mine, uint slot, uint count, uint groupIndex)
{
    if (groupIndex == 0u)
    {
        gsT_ListCount = 0u;
        gsT_Stride = 0u;
    }
    AllMemoryBarrierWithGroupSync();
    if (mine)
    {
        uint k;
        InterlockedAdd(gsT_ListCount, 1u, k);
        gsT_List[k] = slot;
        InterlockedMax(gsT_Stride, count);
    }
    AllMemoryBarrierWithGroupSync();
}

// Task t of the part's list: the guide's slot and its point; `descending`: a guide's points from its tip (a task's parent is then
// the next task). HairTeamTask: task `round` * HAIR_TEAM_THREADS + groupIndex.
bool HairTeamTaskAt(uint t, bool descending, out uint slot, out uint i)
{
    const uint stride = gsT_Stride;
    const uint k = t / max(stride, 1u);
    const uint j = t - k * stride;
    slot = k < gsT_ListCount ? gsT_List[k] : 0u;
    i = descending ? stride - 1u - j : j;
    return k < gsT_ListCount && i < gsT_Count[slot];
}

bool HairTeamTask(uint round, uint groupIndex, bool descending, out uint slot, out uint i)
{
    return HairTeamTaskAt(round * HAIR_TEAM_THREADS + groupIndex, descending, slot, i);
}

// Task t of the sorted collision work (HairTeamSort), or of the part's list when not sorted.
bool HairTeamSortedTask(uint round, uint groupIndex, bool sorted, out uint slot, out uint i)
{
    if (!sorted)
    {
        return HairTeamTask(round, groupIndex, false, slot, i);
    }
    const uint t = round * HAIR_TEAM_THREADS + groupIndex;
    const uint front = gsT_OrderFront;
    const uint entry = t < front ? gsT_Order[min(t, HAIR_TEAM_ORDER - 1u)] : gsT_Order[HAIR_TEAM_ORDER - 1u - min(t - front, HAIR_TEAM_ORDER - 1u)];
    slot = entry & 255u;
    i = entry >> 8u;
    return t < front + gsT_OrderBack;
}

HairRodPose HairTeamHeadStart(uint slot)
{
    HairRodPose pose;
    pose.rotation = HairQuatMake(gsT_HeadStartR.xyz, gsT_HeadStartR.w);
    pose.translation = gsT_HeadStart[slot].xyz;
    pose.scale = gsT_HeadStartScale;
    return pose;
}

HairRodPose HairTeamHeadEnd()
{
    HairRodPose pose;
    pose.rotation = HairQuatMake(gsT_HeadEndR.xyz, gsT_HeadEndR.w);
    pose.translation = gsT_HeadEndT.xyz;
    pose.scale = gsT_HeadEndT.w;
    return pose;
}

HairRodPose HairTeamHeadPose(uint slot)
{
    HairRodPose pose;
    pose.rotation = HairQuatMake(gsT_PoseR[slot].xyz, gsT_PoseR[slot].w);
    pose.translation = gsT_PoseT[slot].xyz;
    pose.scale = gsT_PoseT[slot].w;
    return pose;
}

// The guide's collider frame for a task (HairColliderOf's root shift).
void HairTeamColliderShift(uint slot)
{
    g_HairColliderShift = gsT_Shift[slot].xyz;
    g_HairColliderShiftLength = gsT_Shift[slot].w;
}

// The guide's state between its frame's start and end: hairSimulateBegin.hlsli's names, kept by its thread (only what the parts read:
// step S13a parks the rest, HairTeamPark). No struct-typed statics: DXC folded some whole-struct static copies to their zero start values.
#ifndef HAIR_SIM_SPLIT
static uint t_pointCount;
static uint t_base;
static uint t_restBase;
static float t_airTakenSteps;
static bool t_advance;
static float t_colliderTravel;
static uint t_askedSubsteps;
static uint t_substepCount;
static float t_slide;
static float3 t_clampReaction;
static float t_substepSeconds;
static float t_drag;
static float t_dragShare;
static float t_alongDragShare;
static float3 t_gravityStep;
static float t_stretchCompliance;
static float t_carried;
static bool t_frictionSolve;
static uint t_stretchReleases;
static uint t_frictionOvershoots;
static uint t_contactReleases;
static uint t_contactResolves;
static uint t_contactAdmissions;
static uint t_twistIterations;
static float t_twistResidual;
static uint t_workSolves;
static uint t_workPasses;
static uint t_workBound;
static uint t_workEnergy;
static uint t_workSweeps;
static float t_substepStrainMax;
static uint t_stretchRaised;
static uint t_stretchShortened;
static uint t_stretchDiscarded;
static bool t_guarded;
static uint t_tickTotal;
static float t_guardFrameSeconds;
static uint t_tick;
static uint t_ticks;
static float t_slideSaved;
static float t_airTakenSaved;
static uint t_guardSubsteps;
static uint t_guardSplits;
static uint t_guardRetries;
static uint t_guardExtraPasses;
static uint t_guardCapped;
static bool t_guardFutile;
static bool t_guardSqueezed;
static uint t_substep;
#else
// Step S15a: the split kernels (hairSimulateSplit.hlsli) keep these in memory, a row of Hair.SplitThreads a guide (the same names).
#include "HairShaders/hairSimulateSplitState.hlsli"
#endif

// The guide's rig: the team kernel takes no instance with ties (HairRuntime.cpp), so only its pins (covered points, a cover's).
HairRigGuide HairTeamRig(uint slot)
{
    HairRigGuide rig = (HairRigGuide)0;
    rig.tie = HAIR_INVALID_INDEX;
    rig.tiePoint = HAIR_INVALID_INDEX;
    rig.clampFirst = HAIR_INVALID_INDEX;
    rig.pins = gsT_Pins[slot];
    return rig;
}

// Step S12d: a guide's root frames (this frame's and the previous one's), which the solve's points need to put their rigid poses back:
// kept in scratch rows of the guide's kinematic points that nothing else uses (point 0's first nine, point 1's seventh to ninth). Step
// S13a: with its root rotations (this frame's and the previous one's) in those rows' fourth components, for every guide that takes the
// frame (the serial solve and the frame's end read them there).
void HairTeamStoreFollow(RWStructuredBuffer<float4> scratch, uint base, HairRootFollow follow, HairRootFollow previousFollow, HairQuat rootRotation,
    HairQuat previousRootRotation)
{
    const uint a = HairRodScratchSlot(base);
    const uint b = HairRodScratchSlot(base + 1u);
    scratch[a] = float4(follow.restPosition, follow.scale);
    scratch[a + 1u] = float4(follow.restBasis[0], previousRootRotation.w);
    scratch[a + 2u] = float4(follow.restBasis[1], 0.0f);
    scratch[a + 3u] = float4(follow.restBasis[2], 0.0f);
    scratch[a + 4u] = float4(follow.position, rootRotation.v.x);
    scratch[a + 5u] = float4(follow.basis[0], rootRotation.v.y);
    scratch[a + 6u] = float4(follow.basis[1], rootRotation.v.z);
    scratch[a + 7u] = float4(follow.basis[2], rootRotation.w);
    scratch[a + 8u] = float4(previousFollow.position, previousFollow.scale);
    scratch[b + 6u] = float4(previousFollow.basis[0], previousRootRotation.v.x);
    scratch[b + 7u] = float4(previousFollow.basis[1], previousRootRotation.v.y);
    scratch[b + 8u] = float4(previousFollow.basis[2], previousRootRotation.v.z);
}

HairRootFollow HairTeamLoadFollow(RWStructuredBuffer<float4> scratch, uint base, bool previous)
{
    const uint a = HairRodScratchSlot(base);
    const uint b = HairRodScratchSlot(base + 1u);
    HairRootFollow follow;
    const float4 restPosition = scratch[a];
    follow.restPosition = restPosition.xyz;
    follow.restBasis = float3x3(scratch[a + 1u].xyz, scratch[a + 2u].xyz, scratch[a + 3u].xyz);
    follow.position = scratch[a + 4u].xyz;
    follow.scale = restPosition.w;
    follow.basis = float3x3(scratch[a + 5u].xyz, scratch[a + 6u].xyz, scratch[a + 7u].xyz);
    if (previous)
    {
        const float4 position = scratch[a + 8u];
        follow.position = position.xyz;
        follow.scale = position.w;
        follow.basis = float3x3(scratch[b + 6u].xyz, scratch[b + 7u].xyz, scratch[b + 8u].xyz);
    }
    return follow;
}

HairQuat HairTeamLoadRootRotation(RWStructuredBuffer<float4> scratch, uint base, bool previous)
{
    const uint a = HairRodScratchSlot(base);
    const uint b = HairRodScratchSlot(base + 1u);
    if (previous)
    {
        return HairQuatMake(float3(scratch[b + 6u].w, scratch[b + 7u].w, scratch[b + 8u].w), scratch[a + 1u].w);
    }
    return HairQuatMake(float3(scratch[a + 4u].w, scratch[a + 5u].w, scratch[a + 6u].w), scratch[a + 7u].w);
}

// Step S13a: the rest of what only the guide's frame end reads (hairSimulateEnd.hlsli's names), parked by HairTeamBegin in scratch rows
// of its kinematic points that no pass uses (point 1's first, second and sixth, both points' thirteenth: the passes write those of
// points 2 on only, the cooperative frames' update point 1's third to fifth) instead of kept in registers across the parts.
#define HAIR_TEAM_PARK_KEEPS_FRAMES 1u
#define HAIR_TEAM_PARK_KEEP_SHAPE 2u
#define HAIR_TEAM_PARK_TRACING 4u
#define HAIR_TEAM_PARK_RESET 8u
#define HAIR_TEAM_PARK_PROMOTED 16u
#define HAIR_TEAM_PARK_POROUS_AIR 32u
#define HAIR_TEAM_PARK_WAS_ASLEEP 64u
#define HAIR_TEAM_PARK_ASLEEP 128u
#define HAIR_TEAM_PARK_BROAD_CHECK 256u
#define HAIR_TEAM_PARK_COUNT_TUNNELS 512u
struct HairTeamParked
{
    uint flags;
    uint4 counts; // grid, field, air, leeward points (each at most a guide's points)
    uint innerPoints;
    uint guideState;
    uint solidColliders;
    uint traceCursor;
    uint traceCapacity;
    float4 sums0; // gridPicSum, gridPressureSum, fieldRelativeMax, airSum
    float4 sums1; // airSquares, leewardSum, innerForce, outerForce
    float4 move;  // rootMove, airTaken
};

void HairTeamPark(RWStructuredBuffer<float4> scratch, uint base, uint flags, uint4 counts, uint innerPoints, uint guideState, uint solidColliders,
    uint traceCursor, uint traceCapacity, float4 sums0, float4 sums1, float4 move)
{
    const uint a = HairRodScratchSlot(base);
    const uint b = HairRodScratchSlot(base + 1u);
    scratch[b] = asfloat(uint4(flags | (innerPoints << 16u), counts.x | (counts.y << 8u) | (counts.z << 16u) | (counts.w << 24u), guideState, solidColliders));
    scratch[b + 1u] = asfloat(uint4(traceCursor, traceCapacity, 0u, 0u));
    scratch[b + HAIR_ROD_SCRATCH_HELD] = sums0;
    scratch[a + HAIR_ROD_SCRATCH_FACE] = sums1;
    scratch[b + HAIR_ROD_SCRATCH_FACE] = move;
}

HairTeamParked HairTeamUnpark(RWStructuredBuffer<float4> scratch, uint base)
{
    const uint a = HairRodScratchSlot(base);
    const uint b = HairRodScratchSlot(base + 1u);
    const uint4 w = asuint(scratch[b]);
    const uint2 trace = asuint(scratch[b + 1u].xy);
    HairTeamParked parked;
    parked.flags = w.x & 0xFFFFu;
    parked.innerPoints = w.x >> 16u;
    parked.counts = uint4(w.y & 255u, (w.y >> 8u) & 255u, (w.y >> 16u) & 255u, w.y >> 24u);
    parked.guideState = w.z;
    parked.solidColliders = w.w;
    parked.traceCursor = trace.x;
    parked.traceCapacity = trace.y;
    parked.sums0 = scratch[b + HAIR_ROD_SCRATCH_HELD];
    parked.sums1 = scratch[a + HAIR_ROD_SCRATCH_FACE];
    parked.move = scratch[b + HAIR_ROD_SCRATCH_FACE];
    return parked;
}

// The guide's frame up to its substeps (thread k < 64 for guide k; the others leave at once). False: no substeps here, nothing
// at its end either (HairSimulate's thread returns there).
// Step S16b, the grid gather over the group's threads. HairGridGather (the frame start's, on each guide's thread) takes each of a guide's
// points' own amounts in its cells from every other point of the guide (O(n^2) on one thread; most of the frame start in motion). Before
// HairTeamBegin, for the guides that were simulated and awake in the frame before (`t_preGathered`), every point first works out its place
// in the grid, its velocity and its mass units once (its scratch rows 2 to 4, free until the part's first solve), then each point from 2
// its own amounts, PIC and pressure terms from those (HairGridGather's arithmetic; the amounts are integers, so the order they are summed in
// changes nothing), its change and the two lengths the metrics sum into its scratch rows 0 and 1. HairTeamBegin applies them on the guide's
// thread where it would have gathered (hairSimulateBegin.hlsli), summing the lengths in point order. A guide waking, promoted or reset
// this frame gathers on its thread as before. Every thread calls it.
static bool t_preGathered = false;
void HairTeamPreGather(uint3 groupId, uint groupIndex)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    StructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
    const HairSimGroup simGroup = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    const uint instanceIndex = simGroup.instanceIndex;
    const HairInstanceGPU instance = instances[instanceIndex];
    const HairSimFrameGPU sim = simFrame[0];
    const HairGridStateGPU gridState = gridStates[instanceIndex];
    t_preGathered = false;
    // (One instance a group: the same for every thread.)
    if ((instance.simFlags & HAIR_SIM_FLAG_ENABLED) == 0u || (instance.simFlags & HAIR_SIM_FLAG_RESET) != 0u ||
        instance.guidePointBase == HAIR_INVALID_INDEX || instance.simScratchBase == HAIR_INVALID_INDEX || instance.gridResolution == 0u ||
        !(sim.gridPicShare > 0.0f || sim.gridPressureStep > 0.0f) || sim.stepCount == 0u || gridState.frame != sim.frameNumber ||
        gridState.cellBase != instance.gridCellBase || gridState.resolution != instance.gridResolution)
    {
        return;
    }
    RWStructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    RWStructuredBuffer<float4> simScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH];
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    StructuredBuffer<HairGuidePointRange> guidePointRanges = ResourceDescriptorHeap[HAIR_GUIDE_POINT_RANGES];
    g_HairScratchShift = instance.simScratchBase - instance.guidePointBase;
    const uint rank = HairTeamRank(instance, simGroup, groupIndex); // step S16c
    uint count = 0u;
    if (groupIndex < HAIR_TEAM_GUIDES && groupIndex < simGroup.count && rank < instance.guideCount)
    {
        const HairGuidePointRange range = guidePointRanges[instance.guideBase + rank];
        const uint base = instance.guidePointBase + range.offset;
        const uint stored = guidePoints[base].guideState;
        if (range.count >= 3u && range.count <= HAIR_MAX_GUIDE_SEGMENTS + 1u &&
            (stored & (HAIR_GUIDE_STATE_SIMULATED | HAIR_GUIDE_STATE_ASLEEP)) == HAIR_GUIDE_STATE_SIMULATED)
        {
            count = range.count;
            gsT_Base[groupIndex] = base;
            gsT_Count[groupIndex] = count;
            gsT_Rest[groupIndex] = instance.guideRestBase + range.offset;
            t_preGathered = true;
        }
    }
    HairTeamList(count != 0u, groupIndex, count, groupIndex);
    if (gsT_ListCount == 0u)
    {
        return;
    }
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
    const PerObjectBuffer object = HairSimPreviousModel(perObject[instance.perObjectIndex], simPrevious[instanceIndex]);
    const float3 reference = HairGridReferenceVelocity(object.model, object.prevModel, sim.gridFrameSeconds);
    const uint taskRounds = (gsT_ListCount * gsT_Stride + HAIR_TEAM_THREADS - 1u) / HAIR_TEAM_THREADS;
    uint t0;
    // Every point's place, velocity and mass units (HairGridGather's per-point values).
    for (t0 = 0u; t0 < taskRounds; ++t0)
    {
        uint slot;
        uint i;
        if (!HairTeamTask(t0, groupIndex, false, slot, i))
        {
            continue;
        }
        const uint base = gsT_Base[slot];
        const HairGuidePoint state = guidePoints[base + i];
        const HairGridPlace place = HairGridPlaceOf(state.position, gridState.origin, instance.gridVoxel);
        const float3 velocity = HairGridPointVelocity(state, guidePoints[base + 2u].solverSeconds, reference);
        const uint row = HairRodScratchSlot(base + i);
        simScratch[row + 2u] = float4(place.fraction, asfloat(HairGridPackCell(place.base)));
        simScratch[row + 3u] = float4(velocity, guideRest[gsT_Rest[slot] + i].w * instance.gridMassScale);
        simScratch[row + 4u] = float4(asfloat(place.base), 0.0f);
    }
    AllMemoryBarrierWithGroupSync();
    StructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    const float threshold = sim.gridThreshold * (float)gridState.restMassMax;
    for (t0 = 0u; t0 < taskRounds; ++t0)
    {
        uint slot;
        uint j;
        if (!HairTeamTask(t0, groupIndex, false, slot, j) || j < 2u)
        {
            continue;
        }
        const uint base = gsT_Base[slot];
        const uint n = gsT_Count[slot];
        const uint rowAt = HairRodScratchSlot(base + j);
        const float4 at2 = simScratch[rowAt + 2u];
        const float4 at3 = simScratch[rowAt + 3u];
        HairGridPlace place;
        place.fraction = at2.xyz;
        place.base = asint(simScratch[rowAt + 4u].xyz);
        const float3 velocity = at3.xyz;
        const int3 cellAt = HairGridUnpackCell(asuint(at2.w));
        // The guide's own amounts in this point's eight cells.
        int4 own[8];
        uint corner;
        for (corner = 0u; corner < 8u; ++corner)
        {
            own[corner] = int4(0, 0, 0, 0);
        }
        for (uint k = 0u; k < n; ++k)
        {
            const uint rowK = HairRodScratchSlot(base + k);
            const float4 k2 = simScratch[rowK + 2u];
            if (any(abs(HairGridUnpackCell(asuint(k2.w)) - cellAt) > 1))
            {
                continue;
            }
            HairGridPlace otherPlace;
            otherPlace.fraction = k2.xyz;
            otherPlace.base = asint(simScratch[rowK + 4u].xyz);
            const int3 offset = otherPlace.base - place.base;
            if (any(abs(offset) > 1))
            {
                continue;
            }
            const float4 k3 = simScratch[rowK + 3u];
            for (uint otherCorner = 0u; otherCorner < 8u; ++otherCorner)
            {
                const int3 cornerAt = offset + int3(otherCorner & 1u, (otherCorner >> 1u) & 1u, (otherCorner >> 2u) & 1u);
                if (any(cornerAt < 0) || any(cornerAt > 1) ||
                    HairGridCornerCell(otherPlace.base.x, otherPlace.base.y, otherPlace.base.z, otherCorner, instance.gridResolution) == HAIR_INVALID_INDEX)
                {
                    continue;
                }
                own[(uint)cornerAt.x + 2u * (uint)cornerAt.y + 4u * (uint)cornerAt.z] += HairGridCornerAmounts(otherPlace, otherCorner, k3.w, k3.xyz);
            }
        }
        float3 pic = float3(0.0f, 0.0f, 0.0f);
        float3 push = float3(0.0f, 0.0f, 0.0f);
        for (corner = 0u; corner < 8u; ++corner)
        {
            const uint cell = HairGridCornerCell(place.base.x, place.base.y, place.base.z, corner, instance.gridResolution);
            if (cell == HAIR_INVALID_INDEX)
            {
                continue;
            }
            const uint gridRow = (instance.gridCellBase + cell) * HAIR_GRID_CHANNELS;
            const int totalMass = asint(grid[gridRow + HAIR_GRID_MASS]);
            const int4 others = int4(totalMass, asint(grid[gridRow + HAIR_GRID_MOMENTUM]), asint(grid[gridRow + HAIR_GRID_MOMENTUM + 1u]),
                asint(grid[gridRow + HAIR_GRID_MOMENTUM + 2u])) - own[corner];
            const float weight = HairVolumeCornerWeight(place.fraction.x, place.fraction.y, place.fraction.z, corner);
            pic += float3(HairGridPicTerm(weight, others.y, others.x, totalMass, velocity.x),
                HairGridPicTerm(weight, others.z, others.x, totalMass, velocity.y),
                HairGridPicTerm(weight, others.w, others.x, totalMass, velocity.z));
            const float overpressure = HairGridOverpressure(totalMass, threshold);
            if (overpressure > 0.0f)
            {
                push += float3(
                    HairGridPressureTerm(HairGridCornerGradient(place.fraction.x, place.fraction.y, place.fraction.z, corner, 0u), overpressure, others.x, totalMass),
                    HairGridPressureTerm(HairGridCornerGradient(place.fraction.x, place.fraction.y, place.fraction.z, corner, 1u), overpressure, others.x, totalMass),
                    HairGridPressureTerm(HairGridCornerGradient(place.fraction.x, place.fraction.y, place.fraction.z, corner, 2u), overpressure, others.x, totalMass));
            }
        }
        pic *= sim.gridPicShare;
        if ((sim.gridFlags & HAIR_SIM_GRID_SKIP_HELD) != 0u && guidePoints[base + j].guideBlend > 0.0f)
        {
            pic = float3(0.0f, 0.0f, 0.0f);
        }
        push *= sim.gridPressureStep;
        const float3 change = guidePoints[base + 2u].solverSeconds > 0.0f ? pic + push : float3(0.0f, 0.0f, 0.0f);
        simScratch[rowAt] = float4(change, length(pic));
        simScratch[rowAt + 1u] = float4(length(push), 0.0f, 0.0f, 0.0f);
    }
    AllMemoryBarrierWithGroupSync();
}

bool HairTeamBegin(uint3 groupId, uint groupIndex)
{
    const uint solver = HAIR_SOLVER_ROD;
// (Step S16c: a guide that takes no frame did no work.)
#define HAIR_SIM_LEAVE                                                    {                                                                         if (groupIndex < HAIR_TEAM_GUIDES && groupIndex < simGroup.count)         {                                                                         HairTeamStoreCost(instance, rank, 0u);                            }                                                                     return false;                                                     }
#define HAIR_SIM_TEAM_FRAME 1
#include "HairShaders/hairSimulateBegin.hlsli"
#undef HAIR_SIM_TEAM_FRAME
#undef HAIR_SIM_LEAVE
    t_pointCount = pointCount;
    t_base = base;
    t_restBase = restBase;
    t_airTakenSteps = airTakenSteps;
    t_advance = advance;
    t_colliderTravel = colliderTravel;
    t_askedSubsteps = askedSubsteps;
    t_substepCount = substepCount;
    t_slide = slide;
    t_clampReaction = clampReaction;
    t_substepSeconds = substepSeconds;
    t_drag = drag;
    t_dragShare = dragShare;
    t_alongDragShare = alongDragShare;
    t_gravityStep = gravityStep;
    t_stretchCompliance = stretchCompliance;
    t_carried = carried;
    t_frictionSolve = frictionSolve;
    t_stretchReleases = stretchReleases;
    t_frictionOvershoots = frictionOvershoots;
    t_contactReleases = contactReleases;
    t_contactResolves = contactResolves;
    t_contactAdmissions = contactAdmissions;
    t_twistIterations = twistIterations;
    t_twistResidual = twistResidual;
    t_workSolves = workSolves;
    t_workPasses = workPasses;
    t_workBound = workBound;
    t_workEnergy = workEnergy;
    t_workSweeps = workSweeps;
    t_substepStrainMax = substepStrainMax;
    t_stretchRaised = stretchRaised;
    t_stretchShortened = stretchShortened;
    t_stretchDiscarded = stretchDiscarded;
    t_guarded = guarded;
    t_tickTotal = tickTotal;
    t_guardFrameSeconds = guardFrameSeconds;
    t_tick = tick;
    t_ticks = ticks;
    t_slideSaved = slideSaved;
    t_airTakenSaved = airTakenSaved;
    t_guardSubsteps = guardSubsteps;
    t_guardSplits = guardSplits;
    t_guardRetries = guardRetries;
    t_guardExtraPasses = guardExtraPasses;
    t_guardCapped = guardCapped;
    t_guardFutile = guardFutile;
    t_guardSqueezed = guardSqueezed;
    t_substep = 0u;

    // Step S13a: what only the frame's end reads, parked in the guide's scratch rows (HairTeamPark) rather than kept in registers across
    // the parts; the root frames there too (the solve's rigid poses and the frame's end read them).
    HairTeamStoreFollow(simScratch, base, follow, previousFollow, rootRotation, previousRootRotation);
    HairTeamPark(simScratch, base,
        (keepsFrames ? HAIR_TEAM_PARK_KEEPS_FRAMES : 0u) | (keepShape ? HAIR_TEAM_PARK_KEEP_SHAPE : 0u) | (tracing ? HAIR_TEAM_PARK_TRACING : 0u) |
            (reset ? HAIR_TEAM_PARK_RESET : 0u) | (promoted ? HAIR_TEAM_PARK_PROMOTED : 0u) | (porousAir ? HAIR_TEAM_PARK_POROUS_AIR : 0u) |
            (wasAsleep ? HAIR_TEAM_PARK_WAS_ASLEEP : 0u) | (asleep ? HAIR_TEAM_PARK_ASLEEP : 0u) | (broadCheck ? HAIR_TEAM_PARK_BROAD_CHECK : 0u) |
            (countTunnels ? HAIR_TEAM_PARK_COUNT_TUNNELS : 0u),
        uint4(gridPoints, fieldPoints, airPoints, leewardPoints), innerPoints, guideState, solidColliders, traceCursor, traceCapacity,
        float4(gridPicSum, gridPressureSum, fieldRelativeMax, airSum), float4(airSquares, leewardSum, innerForce, outerForce), float4(rootMove, airTaken));
    // What the other threads need of the guide.
    const uint slot = groupIndex;
    gsT_Base[slot] = base;
    gsT_Count[slot] = pointCount;
    gsT_Rest[slot] = restBase;
    gsT_Mask[slot] = colliderMask;
    gsT_Unmasked[slot] = unmaskedColliders;
    gsT_Pins[slot] = rig.pins;
    gsT_Covered[slot] = covered;
    gsT_CoverPins[slot] = coverPins;
    gsT_Shift[slot] = float4(rootShift, length(rootShift));
    gsT_Fallback[slot] = float4(follow.basis[2], collisionMargin);
    gsT_Material[slot] = float4(staticFriction, kineticFriction, 0.0f, rodParameters.materialLength);
    gsT_Rod = float4(rodParameters.bendCompliance, rodParameters.twistRatio, rodParameters.forceScale, rodParameters.scale);
    gsT_HeadStart[slot] = float4(headStart.translation, 0.0f);
    gsT_HeadStartR = float4(headStart.rotation.v, headStart.rotation.w);
    gsT_HeadStartScale = headStart.scale;
    gsT_HeadEndR = float4(headEnd.rotation.v, headEnd.rotation.w);
    gsT_HeadEndT = float4(headEnd.translation, headEnd.scale);
    gsT_HeadPosed = headPosed ? 1u : 0u;
    gsT_Clamped[slot] = 0u;
    gsT_Tunnels[slot] = 0u;
    gsT_Misses[slot] = broadMisses; // (step S13a: with the frame start's, which the frame's end adds)
    gsT_Closest[slot] = HairTeamOrdered(min(broadClosest, 1.0e6f));
    gsT_Penetration[slot] = 0u;
    return true;
}

// The guide's frame after its substeps (its thread, when HairTeamBegin took it).
void HairTeamEnd(uint3 groupId, uint groupIndex)
{
    const uint slot = groupIndex;
    const bool rod = true;
    const bool fast = false; // (step S17c: hairSimulateEnd.hlsli's)
    const bool framed = true;
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    const HairSimGroup simGroup = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    const uint instanceIndex = simGroup.instanceIndex;
    const HairInstanceGPU instance = instances[instanceIndex];
    const uint rank = HairTeamRank(instance, simGroup, groupIndex); // step S16c
    const HairSimFrameGPU sim = simFrame[0];
    RWStructuredBuffer<float4> simScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH];
    const HairTeamParked parked = HairTeamUnpark(simScratch, t_base);
    RWStructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    StructuredBuffer<HairGuideBinding> guideBindings = ResourceDescriptorHeap[HAIR_GUIDE_BINDINGS];
    const HairGuideBinding binding = guideBindings[instance.guideBase + rank];
    const uint pointCount = t_pointCount;
    const uint base = t_base;
    const bool keepsFrames = (parked.flags & HAIR_TEAM_PARK_KEEPS_FRAMES) != 0u;
    const bool keepShape = (parked.flags & HAIR_TEAM_PARK_KEEP_SHAPE) != 0u;
    const uint guideState = parked.guideState;
    RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    const uint restBase = t_restBase;
    RWStructuredBuffer<uint> simTrace = ResourceDescriptorHeap[HAIR_SIM_TRACE];
    const bool tracing = (parked.flags & HAIR_TEAM_PARK_TRACING) != 0u;
    uint traceCursor = parked.traceCursor;
    const uint traceCapacity = parked.traceCapacity;
    const HairRootFollow follow = HairTeamLoadFollow(simScratch, base, false);
    const HairRigGuide rig = HairTeamRig(slot);
    const bool reset = (parked.flags & HAIR_TEAM_PARK_RESET) != 0u;
    const bool promoted = (parked.flags & HAIR_TEAM_PARK_PROMOTED) != 0u;
    const uint gridPoints = parked.counts.x;
    const float gridPicSum = parked.sums0.x;
    const float gridPressureSum = parked.sums0.y;
    const uint fieldPoints = parked.counts.y;
    const float fieldRelativeMax = parked.sums0.z;
    const uint airPoints = parked.counts.z;
    const float airSum = parked.sums0.w;
    const float airSquares = parked.sums1.x;
    const uint leewardPoints = parked.counts.w;
    const float leewardSum = parked.sums1.y;
    const uint innerPoints = parked.innerPoints;
    const float innerForce = parked.sums1.z;
    const float outerForce = parked.sums1.w;
    const float airTaken = parked.move.w;
    const bool porousAir = (parked.flags & HAIR_TEAM_PARK_POROUS_AIR) != 0u;
    const float airTakenSteps = t_airTakenSteps;
    const float3 rootShift = gsT_Shift[slot].xyz;
    const float3 rootMove = parked.move.xyz;
    const bool advance = t_advance;
    uint pointIndex;
    const uint solidColliders = parked.solidColliders;
    const uint2 coverPins = gsT_CoverPins[slot];
    const uint colliderMask = gsT_Mask[slot];
    const bool wasAsleep = (parked.flags & HAIR_TEAM_PARK_WAS_ASLEEP) != 0u;
    const bool asleep = (parked.flags & HAIR_TEAM_PARK_ASLEEP) != 0u;
    const bool broadCheck = (parked.flags & HAIR_TEAM_PARK_BROAD_CHECK) != 0u;
    const uint broadMisses = gsT_Misses[slot]; // (the frame start's with the substeps')
    const float broadClosest = HairTeamUnordered(gsT_Closest[slot]);
    const uint2 covered = gsT_Covered[slot];
    RWStructuredBuffer<float4> guideFrames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES];
    const HairQuat rootRotation = HairTeamLoadRootRotation(simScratch, base, false);
    const uint substepCount = t_substepCount;
    float slide = t_slide;
    const float3 clampReaction = t_clampReaction;
    const float tieWorst = 0.0f; // (no ties in the team kernel)
    const float substepSeconds = t_substepSeconds;
    const bool frictionSolve = t_frictionSolve;
    const uint frictionSlides = 0u; // (no friction through the solve)
    const uint stretchReleases = t_stretchReleases;
    const uint frictionOvershoots = t_frictionOvershoots;
    const uint clampedPoints = gsT_Clamped[slot]; // (the frame's start clamps none)
    const bool countTunnels = (parked.flags & HAIR_TEAM_PARK_COUNT_TUNNELS) != 0u;
    const uint segmentContacts = 0u; // (no segment contact)
    const uint tunnels = gsT_Tunnels[slot]; // (the frame's start counts none)
    const uint contactReleases = t_contactReleases;
    const uint contactResolves = t_contactResolves;
    const uint contactAdmissions = t_contactAdmissions;
    const float solvePenetration = asfloat(gsT_Penetration[slot]); // (the frame's start measures none)
    const uint twistIterations = t_twistIterations;
    const float twistResidual = t_twistResidual;
    const uint workSolves = t_workSolves;
    const uint workPasses = t_workPasses;
    const uint workBound = t_workBound;
    const uint workEnergy = t_workEnergy;
    const uint workSweeps = t_workSweeps;
    const float substepStrainMax = t_substepStrainMax;
    const uint stretchRaised = t_stretchRaised;
    const uint stretchShortened = t_stretchShortened;
    const uint stretchDiscarded = t_stretchDiscarded;
    const bool guarded = t_guarded;
    const uint guardSubsteps = t_guardSubsteps;
    const uint guardSplits = t_guardSplits;
    const uint guardRetries = t_guardRetries;
    const uint guardExtraPasses = t_guardExtraPasses;
    const uint guardCapped = t_guardCapped;
    const bool guardFutile = t_guardFutile;
    const bool guardSqueezed = t_guardSqueezed;
    g_HairColliderShift = rootShift;
    g_HairColliderShiftLength = length(rootShift);
    // Step S16c (team_order): the guide's serial work this frame, the next frame's sort key: its points times its sweeps on the guide's
    // thread, a solve weighted as eight stretch passes or frames steps (S16b's work model), and two a part for the per-point phases.
    {
        const uint parts = substepCount == 0u ? 0u : guarded ? guardSubsteps + guardRetries + guardSplits : substepCount;
        HairTeamStoreCost(instance, rank, parts == 0u ? 0u : pointCount * (8u * workSolves + workPasses + twistIterations + workBound + 2u * parts));
    }
#include "HairShaders/hairSimulateEnd.hlsli"
}

// Step S11e, a cover's carrier for a point a cover pins (hairSimulateBegin.hlsli's coverStart ... coverMoved, for the task's guide;
// HairColliderOf takes its root shift: HairTeamColliderShift first).
void HairTeamCover(HairInstanceGPU instance, uint colliderCount, float3 rootShift, out HairRodPose coverStart, out HairRodPose coverEnd,
    out bool coverPosed, out bool coverMoved)
{
    coverStart = (HairRodPose)0;
    coverEnd = (HairRodPose)0;
    coverPosed = false;
    coverMoved = false;
    if (instance.coverSlot < colliderCount)
    {
        const HairColliderMotion cover = HairColliderOf(instance.coverSlot);
        coverStart = cover.start;
        coverEnd = cover.end;
        coverPosed = cover.posed != 0u;
        coverMoved = (HairGroupColliderFlags(instance.coverSlot) & HAIR_GROUP_COLLIDER_DISTURBING) != 0u ||
            ((HairGroupColliderFlags(instance.coverSlot) & HAIR_GROUP_COLLIDER_OWN) != 0u && any(rootShift != 0.0f));
    }
}

// One stretch pass of the guide's thread (HairSimulate's step 5 after its collision: the same text, on the t_ statics).
void HairTeamStretchPass(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> simScratch, uint pass, uint slot)
{
    const bool rod = true;
    const uint base = t_base;
    const uint pointCount = t_pointCount;
    const HairRigGuide rig = HairTeamRig(slot);
    HairRootFollow follow = (HairRootFollow)0;
    follow.basis[2] = gsT_Fallback[slot].xyz; // (only its third axis: the normalizations' fallback)
    const bool frictionSolve = t_frictionSolve;
    StructuredBuffer<HairSimFrameGPU> stretchFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    const uint simFrameFlags = stretchFrame[0].testFlags;
    const bool stretchBound = true;
    const bool stretchMeasure = true;
    const float stretchCompliance = t_stretchCompliance;
    const uint colliderMask = gsT_Mask[slot];
    const float frameShare = 0.0f; // (friction through the solve only, which is HairSimulateRodCS's)
    const float collisionMargin = gsT_Fallback[slot].w;
    const float staticFriction = gsT_Material[slot].x;
    HairRodReleased released = (HairRodReleased)0;
    uint workSweeps = t_workSweeps;
    uint workBound = t_workBound;
    uint stretchRaised = t_stretchRaised;
    uint stretchShortened = t_stretchShortened;
    uint stretchDiscarded = t_stretchDiscarded;
    uint stretchReleases = t_stretchReleases;
    bool raisedThisFrame = false;
    uint pointIndex;
    // Stretch. Constraint c joins points c and c + 1, for c = 1 .. n - 2 (segment 0 is kinematic):
    // C = |x[c+1] - x[c]| - rest, with unit gradient n[c] at the upper point and -n[c] at the lower. With unit
    // inverse masses (0 for point 1) the system for the multipliers has the diagonal w[c] + 1 + compliance and
    // the off-diagonals -dot(n[c-1], n[c]). Forward elimination keeps each row's pivot and right side in the
    // upper point's scratch; back substitution moves the points.
    float3 normalBefore = float3(0.0f, 0.0f, 0.0f);
    float pivotBefore = 1.0f;
    float solvedBefore = 0.0f;
    float strainBefore = 0.0f; // the largest |strain| before the pass (stretchMeasure)
    uint constraint;
    // Step S13a: each sweep's points are read a constraint ahead (a point's position and rigid pose carried from one constraint to the
    // next), so the guide thread's reads wait while it works on the constraint before. The same values: only when they are read changes.
    // (Step S13b: in plain vectors, not HairGuidePoint copies: HairRodRestA has why.)
    float3 lowerPosition = guidePoints[base + 1u].position;
    float3 lowerRigid = guidePoints[base + 1u].rigid;
    float3 upperPosition = guidePoints[base + min(2u, pointCount - 1u)].position;
    float3 upperRigid = guidePoints[base + min(2u, pointCount - 1u)].rigid;
    for (constraint = 1u; constraint + 1u < pointCount; ++constraint)
    {
        const uint ahead = min(constraint + 2u, pointCount - 1u);
        const float3 aheadPosition = guidePoints[base + ahead].position;
        const float3 aheadRigid = guidePoints[base + ahead].rigid;
        const float3 delta = upperPosition - lowerPosition;
        const float3 restDelta = upperRigid - lowerRigid;
        // Step S7: pins are anchors too (and a segment between two is not measured: a sliding tie stretches it).
        const bool lowerPinned = constraint == 1u || HairRodBit(rig.pins, constraint);
        const bool upperPinned = HairRodBit(rig.pins, constraint + 1u);
        if (stretchMeasure && !(lowerPinned && upperPinned))
        {
            strainBefore = max(strainBefore, HairRodSegmentStrain(lowerPosition, upperPosition, length(restDelta)));
        }
        const float3 normal = HairSafeNormalizeOrRest(delta, restDelta, follow.basis[2]);
        // Friction through the solve (step S4e): a held point is an anchor of the stretch passes (inverse mass 0), and a
        // row between anchors (or an anchor and point 1) moves nothing and keeps its residual (its multiplier is the
        // share each end would take if free: the demand on its anchors).
        // Stage 4 M1: with the drag in the solve's mass, each point's inverse mass (1 without).
        const float lowerWeight = lowerPinned || (frictionSolve && HairRodHeld(released, constraint)) ? 0.0f : HairRodSolveWeight(simScratch, base + constraint);
        const float upperWeight = upperPinned || (frictionSolve && HairRodHeld(released, constraint + 1u)) ? 0.0f : HairRodSolveWeight(simScratch, base + constraint + 1u);
        const float offDiagonal = -lowerWeight * dot(normalBefore, normal);
        float pivot = lowerWeight + upperWeight + stretchCompliance - offDiagonal * offDiagonal / pivotBefore;
        if (lowerWeight == 0.0f && upperWeight == 0.0f)
        {
            pivot = constraint == 1u ? 1.0f : 2.0f;
        }
        const float solved = (length(restDelta) - length(delta) - offDiagonal * solvedBefore) / pivot;
        guidePoints[base + constraint + 1u].scratch0 = pivot;
        guidePoints[base + constraint + 1u].scratch1 = solved;
        normalBefore = normal;
        pivotBefore = pivot;
        solvedBefore = solved;
        lowerPosition = upperPosition;
        lowerRigid = upperRigid;
        upperPosition = aheadPosition;
        upperRigid = aheadRigid;
    }
    float3 normalAfter = float3(0.0f, 0.0f, 0.0f);
    float multiplierAfter = 0.0f;
    // The bound can act only on a pass that starts with the largest strain above HAIR_ROD_STRETCH_BOUND_ABOVE; any
    // other takes its whole correction, so it moves the points directly (the same arithmetic, without the scratch
    // and the strain sweep after: step S4f). Friction through the solve always takes the weighted path.
    // Step S7: pins are anchors (inverse mass 0). Step S12c: a guide with pins takes the direct path too (before, always the
    // weighted one: a strain sweep and a second sweep a pass for every guide under a cover, the same moves).
    const bool boundedPass = rod && stretchMeasure && (frictionSolve || strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE);
    const bool pinnedGuide = (rig.pins.x | rig.pins.y) != 0u;
    // (From the tip, the next constraint's lower point read ahead; a point's position is written only as the upper point of its
    // constraint, after it was read as the lower point of the one above.)
    float2 upperScratch = float2(0.0f, 0.0f); // (scratch0, scratch1)
    float2 lowerScratch = float2(0.0f, 0.0f);
    // Step S16b (rod_stretch_skip): the largest |strain| after the pass, each segment's once both its points are where the pass leaves them
    // (the measure HairRodGuardStrain takes); the bounded path leaves it unknown.
    const bool measureAfter = (simFrameFlags & HAIR_SIM_TEST_STRETCH_SKIP) != 0u;
    float strainAfter = boundedPass || !measureAfter ? 1.0f : 0.0f;
    float3 movedAbove = float3(0.0f, 0.0f, 0.0f);
    float3 rigidAbove = float3(0.0f, 0.0f, 0.0f);
    if (!boundedPass)
    {
        upperPosition = guidePoints[base + pointCount - 1u].position;
        upperRigid = guidePoints[base + pointCount - 1u].rigid;
        upperScratch = float2(guidePoints[base + pointCount - 1u].scratch0, guidePoints[base + pointCount - 1u].scratch1);
        lowerPosition = guidePoints[base + pointCount - 2u].position;
        lowerRigid = guidePoints[base + pointCount - 2u].rigid;
        lowerScratch = float2(guidePoints[base + pointCount - 2u].scratch0, guidePoints[base + pointCount - 2u].scratch1);
    }
    for (constraint = pointCount - 2u; constraint >= 1u && !boundedPass; --constraint)
    {
        const uint ahead = constraint - 1u;
        const float3 nextPosition = guidePoints[base + ahead].position;
        const float3 nextRigid = guidePoints[base + ahead].rigid;
        const float2 nextScratch = float2(guidePoints[base + ahead].scratch0, guidePoints[base + ahead].scratch1);
        const float3 normal = HairSafeNormalizeOrRest(upperPosition - lowerPosition, upperRigid - lowerRigid, follow.basis[2]);
        float multiplier;
        if (g_HairDragInSolve || pinnedGuide)
        {
            // Stage 4 M1: the point's inverse mass in the back substitution (the bounded path's arithmetic).
            const float upperWeight = HairRodBit(rig.pins, constraint + 1u) ? 0.0f : g_HairDragInSolve ? HairRodSolveWeight(simScratch, base + constraint + 1u) : 1.0f;
            multiplier = upperScratch.y + upperWeight * dot(normal, normalAfter) * multiplierAfter / upperScratch.x;
            upperPosition += (normal * multiplier - normalAfter * multiplierAfter) * upperWeight;
        }
        else
        {
            multiplier = upperScratch.y + dot(normal, normalAfter) * multiplierAfter / upperScratch.x;
            upperPosition += normal * multiplier - normalAfter * multiplierAfter;
        }
        guidePoints[base + constraint + 1u].position = upperPosition;
        if (measureAfter && constraint + 2u < pointCount && !(HairRodBit(rig.pins, constraint + 1u) && HairRodBit(rig.pins, constraint + 2u)))
        {
            strainAfter = max(strainAfter, HairRodSegmentStrain(upperPosition, movedAbove, length(rigidAbove - upperRigid)));
        }
        movedAbove = upperPosition;
        rigidAbove = upperRigid;
        normalAfter = normal;
        multiplierAfter = multiplier;
        upperPosition = lowerPosition;
        upperRigid = lowerRigid;
        upperScratch = lowerScratch;
        lowerPosition = nextPosition;
        lowerRigid = nextRigid;
        lowerScratch = nextScratch;
    }
    if (measureAfter && !boundedPass && pointCount >= 3u && !HairRodBit(rig.pins, 2u))
    {
        // (The lowest segment: kinematic point 1, unmoved, to point 2.)
        strainAfter = max(strainAfter, HairRodSegmentStrain(guidePoints[base + 1u].position, movedAbove, length(rigidAbove - guidePoints[base + 1u].rigid)));
    }
    t_passStrainAfter = strainAfter;
    if (boundedPass)
    {
        // Step S4d: the same moves, kept in the first float4 of each point's rod scratch (free after the solve) with
        // the points not yet moved; then the share of them taken: all of it, or with the bound
        // (HAIR_ROD_STRETCH_BOUND_ABOVE in HairRodShared.h) half as much again until the largest strain is not
        // raised, or none.
        // With friction through the solve each anchor's push from the rows that move a neighbour goes in the second
        // float4 of its scratch, and from rows between anchors in the third (free after the solve too).
        bool afterBetween = false; // row constraint + 1 is between anchors
        for (constraint = pointCount - 2u; constraint >= 1u; --constraint)
        {
            const HairGuidePoint lower = guidePoints[base + constraint];
            const HairGuidePoint upper = guidePoints[base + constraint + 1u];
            const float3 normal = HairSafeNormalizeOrRest(upper.position - lower.position, upper.rigid - lower.rigid, follow.basis[2]);
            const bool upperAnchor = (frictionSolve && HairRodHeld(released, constraint + 1u)) || HairRodBit(rig.pins, constraint + 1u);
            const float upperWeight = upperAnchor ? 0.0f : HairRodSolveWeight(simScratch, base + constraint + 1u); // stage 4 M1
            const float multiplier = upper.scratch1 + upperWeight * dot(normal, normalAfter) * multiplierAfter / upper.scratch0;
            simScratch[HairRodScratchSlot(base + constraint + 1u)] = float4((normal * multiplier - normalAfter * multiplierAfter) * upperWeight, 0.0f);
            const bool between = upperAnchor && (constraint == 1u || HairRodHeld(released, constraint));
            if (upperAnchor)
            {
                const float3 own = normal * multiplier;
                const float3 after = normalAfter * multiplierAfter;
                simScratch[HairRodScratchSlot(base + constraint + 1u) + 1u] = float4((between ? 0.0f : 1.0f) * own - (afterBetween ? 0.0f : 1.0f) * after, 0.0f);
                simScratch[HairRodScratchSlot(base + constraint + 1u) + 2u] = float4((between ? 1.0f : 0.0f) * own - (afterBetween ? 1.0f : 0.0f) * after, 0.0f);
            }
            afterBetween = between;
            normalAfter = normal;
            multiplierAfter = multiplier;
        }
        float share = 1.0f;
        float trial = 1.0f;
        bool raised = false;
        ++workSweeps; // the moves applied
        // (Step S12c: a pass that starts at or under the bound's threshold cannot be raised: no strain sweep.)
        for (uint attempt = 0u; attempt <= HAIR_ROD_STRETCH_BOUND_HALVINGS && strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE; ++attempt)
        {
            // The largest strain with `trial` of the moves taken.
            ++workBound;
            float strainAfter = 0.0f;
            float3 lowerPosition = guidePoints[base + 1u].position;
            float3 lowerRigid = guidePoints[base + 1u].rigid;
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                const float3 upperPosition = guidePoints[base + pointIndex].position +
                    simScratch[HairRodScratchSlot(base + pointIndex)].xyz * trial;
                const float3 upperRigid = guidePoints[base + pointIndex].rigid;
                if (!((pointIndex == 2u || HairRodBit(rig.pins, pointIndex - 1u)) && HairRodBit(rig.pins, pointIndex)))
                {
                    strainAfter = max(strainAfter, HairRodSegmentStrain(lowerPosition, upperPosition, length(upperRigid - lowerRigid)));
                }
                lowerPosition = upperPosition;
                lowerRigid = upperRigid;
            }
            const float threshold = HAIR_ROD_STRETCH_BOUND_ABOVE;
            if (attempt == 0u)
            {
                raised = strainBefore > threshold && strainAfter > strainBefore;
                if (!raised || !stretchBound)
                {
                    break;
                }
                share = 0.0f;
            }
            else if (strainAfter <= strainBefore)
            {
                share = trial;
                break;
            }
            trial *= 0.5f;
        }
        if (raised)
        {
            ++stretchRaised;
            raisedThisFrame = true;
            if (stretchBound)
            {
                if (share > 0.0f)
                {
                    ++stretchShortened;
                }
                else
                {
                    ++stretchDiscarded;
                }
            }
        }
        for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
        {
            guidePoints[base + pointIndex].position += simScratch[HairRodScratchSlot(base + pointIndex)].xyz * share;
        }
        // Friction through the solve (step S4e): an anchor's holding impulse takes the pass's push from the rows that
        // moved a neighbour; one whose holding, with the rows between anchors' demand, leaves the cone of its normal
        // impulse slides (inverse mass back) from the next pass.
        for (pointIndex = 2u; pointIndex < pointCount && frictionSolve; ++pointIndex)
        {
            if (!HairRodHeld(released, pointIndex))
            {
                continue;
            }
            const uint slot = HairRodScratchSlot(base + pointIndex);
            float3 normalA;
            float3 normalB;
            HairRodContactNormals(guidePoints[base + pointIndex].position, colliderMask, frameShare, collisionMargin, normalA, normalB);
            const HairRodContact span = HairRodContactSpan(normalA, normalB, true, true);
            float3 rowsPush = simScratch[slot + 1u].xyz * share;
            float3 anchorPush = simScratch[slot + 2u].xyz * share;
            rowsPush -= span.e0 * dot(rowsPush, span.e0) + span.e1 * dot(rowsPush, span.e1);
            anchorPush -= span.e0 * dot(anchorPush, span.e0) + span.e1 * dot(anchorPush, span.e1);
            float4 friction = simScratch[slot + HAIR_ROD_SCRATCH_FRICTION];
            friction.xyz += rowsPush;
            simScratch[slot + HAIR_ROD_SCRATCH_FRICTION] = friction;
            if (length(friction.xyz + anchorPush) > staticFriction * friction.w)
            {
                released.slid = HairRodSetBit(released.slid, pointIndex);
                ++stretchReleases;
            }
        }
    }
    t_workSweeps = workSweeps;
    t_workBound = workBound;
    t_stretchRaised = stretchRaised;
    t_stretchShortened = stretchShortened;
    t_stretchDiscarded = stretchDiscarded;
    t_stretchReleases = stretchReleases;
}

// The guide's HairRodParameters as the frames' update reads them (its material length in gsT_Material.w).
HairRodParameters HairTeamFramesParameters(uint slot)
{
    HairRodParameters p = (HairRodParameters)0;
    p.bendCompliance = gsT_Rod.x;
    p.twistRatio = gsT_Rod.y;
    p.forceScale = gsT_Rod.z;
    p.scale = gsT_Rod.w;
    p.materialLength = gsT_Material[slot].w;
    return p;
}

// Frame k (>= 1) of a guide as HairRodFramesEnergy takes it: as stored, turned about its segment by `share` of its last step's turn
// (its point's scratch1).
HairQuat HairTeamFrameTurned(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<float4> restPoints,
    uint base, uint rest, uint k, float share, float3 fallback, out float3 direction)
{
    const float3 restDirection = HairSfNormalize(restPoints[rest + k + 1u].xyz - restPoints[rest + k].xyz, fallback);
    const HairQuat frame = HairRodLoadFrame(frames, base + k, 0u);
    direction = HairSfNormalizeOrTurned(guidePoints[base + k + 1u].position - guidePoints[base + k].position, frame, restDirection);
    return HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction, guidePoints[base + k].scratch1 * share), frame));
}

// Frame k's two terms of HairRodFramesEnergy (the bend of point k + 2, the twist of joint k), every frame turned by `share`.
float2 HairTeamFramesEnergy(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<HairGuideRodRest> rests,
    StructuredBuffer<float4> restPoints, uint base, uint rest, uint n, uint k, HairRodParameters p, float3 fallback, float share)
{
    float3 direction;
    const HairQuat frame = HairTeamFrameTurned(guidePoints, frames, restPoints, base, rest, k, share, fallback, direction);
    float3 directionBefore;
    HairQuat before = HairRodLoadFrame(frames, base, 0u);
    if (k > 1u)
    {
        before = HairTeamFrameTurned(guidePoints, frames, restPoints, base, rest, k - 1u, share, fallback, directionBefore);
    }
    const float3 restAt = restPoints[rest + k].xyz;
    const float3 restNext = restPoints[rest + k + 1u].xyz;
    const float3 restDirection = HairSfNormalize(restNext - restAt, fallback);
    const float3 restDirectionBefore = HairSfNormalize(restAt - restPoints[rest + k - 1u].xyz, fallback);
    const float3 xBefore = guidePoints[base + k - 1u].position;
    const float3 xAt = guidePoints[base + k].position;
    const float3 xNext = guidePoints[base + k + 1u].position;
    float bend = 0.0f;
    if (k + 2u < n)
    {
        const float3 restOffset = (restPoints[rest + k + 2u].xyz - restNext) * p.scale;
        const float compliance = HairRodBendComplianceOf(p.bendCompliance, length(restOffset), p.materialLength) / HairRodStiffness(rests[rest + k + 2u]);
        const float3 goal = HairQuatRotate(frame, restOffset + HairRodRestShift(rests[rest + k + 2u].bend, compliance, p.forceScale, length(restOffset)));
        bend = HairRodBendEnergy(direction, goal, guidePoints[base + k + 2u].position - xNext, length(restOffset), compliance);
    }
    const float segmentLength = length(restNext - restAt) * p.scale;
    const float twistCompliance = HairRodTwistCompliance(HairRodBendComplianceOf(p.bendCompliance, segmentLength, p.materialLength) / HairRodStiffness(rests[rest + k + 1u]),
        p.twistRatio, segmentLength);
    const float coupling = HairRodFoldWeight(xAt - xBefore, xNext - xAt, HAIR_ROD_FOLD_GUARD_SMALL) / twistCompliance;
    const float residual = HairRodTwistAngle(before, restDirectionBefore, frame, restDirection, direction) -
        HairRodRestTwist(rests[rest + k + 1u].twist * p.scale, twistCompliance, p.forceScale);
    return float2(bend, 0.5f * coupling * residual * residual);
}

// The largest |strain| of each HAIR_TEAM_MEASURE guide's segments from point 1 on (HairRodGuardStrain's, a segment between two kinematic
// points left out), into gsT_Strain; with HAIR_TEAM_TRIAL, of its points moved by gsT_Trial of the moves in their first scratch row
// (the bounded stretch pass's attempts). Every thread calls it (barriers before and after).
void HairTeamMeasure(uint taskRounds, uint groupIndex, RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> simScratch)
{
    AllMemoryBarrierWithGroupSync();
    for (uint t0 = 0u; t0 < taskRounds; ++t0)
    {
        uint slot;
        uint i;
        if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_MEASURE) == 0u)
        {
            continue;
        }
        const uint2 pins = gsT_Pins[slot];
        if ((i == 2u || HairRodBit(pins, i - 1u)) && HairRodBit(pins, i))
        {
            continue;
        }
        const uint base = gsT_Base[slot];
        const HairGuidePoint lower = guidePoints[base + i - 1u];
        const HairGuidePoint upper = guidePoints[base + i];
        float3 lowerPosition = lower.position;
        float3 upperPosition = upper.position;
        if ((gsT_Flags[slot] & HAIR_TEAM_TRIAL) != 0u)
        {
            const float trial = gsT_Trial[slot];
            upperPosition = upper.position + simScratch[HairRodScratchSlot(base + i)].xyz * trial;
            if (i > 2u)
            {
                lowerPosition = lower.position + simScratch[HairRodScratchSlot(base + i - 1u)].xyz * trial;
            }
        }
        InterlockedMax(gsT_Strain[slot], asuint(HairRodSegmentStrain(lowerPosition, upperPosition, length(upper.rigid - lower.rigid))));
    }
    AllMemoryBarrierWithGroupSync();
}

// The solve's points (step S13b: packed): the solving guides' points 2 .. n - 1 laid end to end, each guide the part's largest count less
// two places, HAIR_TEAM_WAVE - 2 own places a wave and round, so that several short guides share a wave (S12d gave each guide its own runs
// of a wave). A point's rows and contact reach the neighbours that need them by WaveReadLaneAt: `fromRoot`, the work that reads the two
// points before each (a wave's first two lanes hold the two places before its own); otherwise the two after (its last two lanes hold the
// next wave's first two places). A neighbour across a guide's start is never read (its blocks are zero for points 2 and 3).
uint HairTeamSolveSpan()
{
    return max(gsT_Stride, 3u) - 2u;
}

uint HairTeamSolveRounds()
{
    const uint waves = (gsT_ChunkCount * HairTeamSolveSpan() + HAIR_TEAM_WAVE - 3u) / (HAIR_TEAM_WAVE - 2u);
    return (waves + HAIR_TEAM_WAVES - 1u) / HAIR_TEAM_WAVES;
}

// Lane `lane` of wave `wave` in round `round`: its guide's slot and point `i`, whether it holds one, and whether the point is the wave's
// own to write (`writes`; the other lanes are a neighbour wave's).
bool HairTeamSolveTask(uint round, uint wave, uint lane, bool fromRoot, out uint slot, out uint i, out bool writes)
{
    const uint span = HairTeamSolveSpan();
    const uint at = (round * HAIR_TEAM_WAVES + wave) * (HAIR_TEAM_WAVE - 2u) + lane;
    const uint place = fromRoot ? at - 2u : at; // (wraps for the first wave's two lanes before: no guide)
    const uint k = place / span;
    slot = k < gsT_ChunkCount ? gsT_Chunk[k] : 0u;
    i = 2u + (place - k * span);
    const bool holds = (!fromRoot || at >= 2u) && k < gsT_ChunkCount && i < gsT_Count[slot];
    writes = holds && (fromRoot ? lane >= 2u : lane < HAIR_TEAM_WAVE - 2u);
    return holds;
}

// Step S13b (hair.sim team_parallel bits 1 and 2): the stretch passes' and the frames' tridiagonals solved in one wave, without the guide's
// thread. A wave's lanes are laid over whole guides of the part's list: each guide HairTeamWaveSpan lanes (the part's most points less two:
// constraints or frames 1 .. n - 2), HAIR_TEAM_WAVE / span guides a wave, so a guide's rows reach each other by WaveReadLaneAt. Only when a
// guide fits a wave (span <= HAIR_TEAM_WAVE).
uint HairTeamWaveSpan()
{
    return max(gsT_Stride, 3u) - 2u;
}

bool HairTeamWaveFits()
{
    return gsT_Stride <= HAIR_TEAM_WAVE + 2u;
}

uint HairTeamWaveRounds()
{
    const uint each = HAIR_TEAM_WAVE / HairTeamWaveSpan();
    const uint waves = (gsT_ListCount + each - 1u) / each;
    return (waves + HAIR_TEAM_WAVES - 1u) / HAIR_TEAM_WAVES;
}

// The doublings that span a guide's lanes: 2^steps >= span.
uint HairTeamWaveSteps()
{
    const uint span = HairTeamWaveSpan();
    return span > 1u ? firstbithigh(span - 1u) + 1u : 0u;
}

// Lane `lane` of wave `wave` in round `round`: its guide's slot and its place j in the guide's lanes (row j + 1), the guide's first lane.
bool HairTeamWaveTask(uint round, uint wave, uint lane, out uint slot, out uint j, out uint first)
{
    const uint span = HairTeamWaveSpan();
    const uint each = HAIR_TEAM_WAVE / span;
    const uint g = lane / span;
    j = lane - g * span;
    first = g * span;
    const uint k = (round * HAIR_TEAM_WAVES + wave) * each + g;
    slot = g < each && k < gsT_ListCount ? gsT_List[k] : 0u;
    return g < each && k < gsT_ListCount;
}

// The tridiagonal rows of the wave's lanes, a x[lane - 1] + b x[lane] + c x[lane + 1] = d, solved by parallel cyclic reduction: each
// doubling takes the rows `stride` before and after into the lane's row, so after `steps` doublings no row reaches another and x = d / b.
// A system's end rows have a (first) and c (last) zero, so the systems of a wave stay apart; a lane without a row holds 0 x = 0 as 1 x = 0.
// Every lane of the wave calls it (uniform `steps`).
float HairTeamCyclicSolve(float a, float b, float c, float d, uint lane, uint steps)
{
    for (uint s = 0u; s < steps; ++s)
    {
        const uint stride = 1u << s;
        const bool hasLeft = lane >= stride;
        const bool hasRight = lane + stride < HAIR_TEAM_WAVE;
        const uint left = hasLeft ? lane - stride : lane;
        const uint right = hasRight ? lane + stride : lane;
        const float aLeft = WaveReadLaneAt(a, left);
        const float bLeft = WaveReadLaneAt(b, left);
        const float cLeft = WaveReadLaneAt(c, left);
        const float dLeft = WaveReadLaneAt(d, left);
        const float aRight = WaveReadLaneAt(a, right);
        const float bRight = WaveReadLaneAt(b, right);
        const float cRight = WaveReadLaneAt(c, right);
        const float dRight = WaveReadLaneAt(d, right);
        const float alpha = hasLeft && a != 0.0f ? -a / bLeft : 0.0f;
        const float gamma = hasRight && c != 0.0f ? -c / bRight : 0.0f;
        b = b + alpha * cLeft + gamma * aRight;
        d = d + alpha * dLeft + gamma * dRight;
        a = alpha * aLeft;
        c = gamma * cRight;
    }
    return d / b;
}

// The largest `v` of the lane's guide (lanes first .. first + span - 1), on every lane (every lane of the wave calls it).
float HairTeamWaveMax(float v, uint lane, uint j, uint first, uint steps)
{
    for (uint s = 0u; s < steps; ++s)
    {
        const uint stride = 1u << s;
        const float other = WaveReadLaneAt(v, lane >= stride ? lane - stride : lane);
        v = j >= stride ? max(v, other) : v;
    }
    return WaveReadLaneAt(v, min(first + HairTeamWaveSpan() - 1u, HAIR_TEAM_WAVE - 1u));
}

float3 HairTeamShuffle3(float3 v, uint lane)
{
    return float3(WaveReadLaneAt(v.x, lane), WaveReadLaneAt(v.y, lane), WaveReadLaneAt(v.z, lane));
}

HairGrad4 HairTeamShuffleGrad(HairGrad4 g, uint lane)
{
    HairGrad4 r;
    r.r0 = HairTeamShuffle3(g.r0, lane);
    r.r1 = HairTeamShuffle3(g.r1, lane);
    r.r2 = HairTeamShuffle3(g.r2, lane);
    r.r3 = HairTeamShuffle3(g.r3, lane);
    return r;
}

HairRodContact HairTeamShuffleContact(HairRodContact c, uint lane)
{
    HairRodContact r;
    r.e0 = HairTeamShuffle3(c.e0, lane);
    r.e1 = HairTeamShuffle3(c.e1, lane);
    r.keep = WaveReadLaneAt(c.keep, lane);
    return r;
}

// The guide's released contact normals as HairRodSolve takes them (no static friction here: held and slid empty).
HairRodReleased HairTeamReleased(uint slot)
{
    HairRodReleased released;
    released.a = uint2(gsT_ReleasedA0[slot], gsT_ReleasedA1[slot]);
    released.b = uint2(gsT_ReleasedB0[slot], gsT_ReleasedB1[slot]);
    released.held = uint2(0u, 0u);
    released.slid = uint2(0u, 0u);
    return released;
}

HairRodParameters HairTeamSolveParameters(uint slot)
{
    HairRodParameters p = HairTeamFramesParameters(slot);
    const float seconds = gsT_Part[slot].w;
    p.inverseStepSquared = 1.0f / (seconds * seconds);
    p.substepSeconds = seconds;
    p.margin = gsT_Fallback[slot].w;
    p.staticFriction = gsT_Material[slot].x;
    p.kineticFriction = gsT_Material[slot].y;
    p.frictionSolve = 0.0f;
    return p;
}

// A point's contact and rows in the solve (HairRodSolve's arithmetic for one point of the task's guide; HairTeamColliderShift first).
void HairTeamSolvePoint(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, RWStructuredBuffer<float4> frames,
    StructuredBuffer<HairGuideRodRest> rests, StructuredBuffer<float4> restPoints, uint slot, uint i, HairRodParameters p, HairRodReleased released,
    out HairRodContact contact, out float3 prescribed, out float3 normalA, out float3 normalB, out HairRodRows rows, out float bendCompliance)
{
    const uint base = gsT_Base[slot];
    const uint rest = gsT_Rest[slot];
    const float3 x = guidePoints[base + i].position;
    contact = HairRodNoContact();
    contact.keep = 0.0f;
    prescribed = float3(0.0f, 0.0f, 0.0f);
    normalA = prescribed;
    normalB = prescribed;
    if (!HairRodBit(gsT_Pins[slot], i))
    {
        const uint row = HairRodScratchSlot(base + i);
        contact = HairRodPointContact(x, gsT_Mask[slot], gsT_Part[slot].x, p.margin, released, i, scratch[row + HAIR_ROD_SCRATCH_HELD],
            float4(0.0f, 0.0f, 0.0f, 0.0f), scratch[row + HAIR_ROD_SCRATCH_FACE], false, normalA, normalB, prescribed);
        contact.keep *= HairRodSolveWeight(scratch, base + i);
    }
    rows = HairRodPointRows(frames, rests[rest + i], p, base, i, x, guidePoints[base + i - 1u].position, guidePoints[base + i - 2u].position,
        restPoints[rest + i].xyz, restPoints[rest + i - 1u].xyz, restPoints[rest + i - 2u].xyz, gsT_Fallback[slot].xyz, bendCompliance);
}

// This round's solving guides, listed in gsT_Chunk (two barriers).
void HairTeamSolveChunks(bool solving, uint slotMine, uint groupIndex)
{
    if (groupIndex == 0u)
    {
        gsT_ChunkCount = 0u;
    }
    AllMemoryBarrierWithGroupSync();
    if (solving)
    {
        uint k;
        InterlockedAdd(gsT_ChunkCount, 1u, k);
        gsT_Chunk[k] = slotMine;
    }
    AllMemoryBarrierWithGroupSync();
}

// Step S12d, the banded solves of the guides that take them (HairRodSolve's arithmetic, re-solved while contacts are let go of, up to
// HAIR_ROD_CONTACT_SOLVES): each point's contact, rows and blocks on its own lane; on the guide's thread only the block elimination from
// the root and the multipliers' recurrence from the tip; each point's move, its contact decisions and its admissions on its lane again.
// Every thread calls it.
void HairTeamSolve(uint groupIndex, bool stepping, inout uint workSweeps, inout uint workSolves, inout uint contactReleases,
    inout uint contactResolves, inout uint contactAdmissions, RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> simScratch,
    RWStructuredBuffer<float4> guideFrames, StructuredBuffer<HairGuideRodRest> rodRests, StructuredBuffer<float4> guideRest)
{
    const uint slotMine = groupIndex;
    const uint wave = groupIndex / HAIR_TEAM_WAVE;
    const uint lane = groupIndex % HAIR_TEAM_WAVE;
    bool solving = stepping;
    uint2 releasedA = uint2(0u, 0u);
    uint2 releasedB = uint2(0u, 0u);
    for (uint solve = 0u;; ++solve)
    {
        if (solving)
        {
            gsT_ReleasedA0[slotMine] = releasedA.x;
            gsT_ReleasedA1[slotMine] = releasedA.y;
            gsT_ReleasedB0[slotMine] = releasedB.x;
            gsT_ReleasedB1[slotMine] = releasedB.y;
            gsT_Releases[slotMine] = 0u;
            gsT_Admissions[slotMine] = 0u;
            gsT_Flags[slotMine] = (gsT_Flags[slotMine] & ~(HAIR_TEAM_UNDO | HAIR_TEAM_LAST_SOLVE)) | HAIR_TEAM_SOLVE |
                (solve + 1u == HAIR_ROD_CONTACT_SOLVES ? HAIR_TEAM_LAST_SOLVE : 0u);
        }
        else if (groupIndex < HAIR_TEAM_GUIDES)
        {
            gsT_Flags[slotMine] &= ~(HAIR_TEAM_SOLVE | HAIR_TEAM_UNDO | HAIR_TEAM_LAST_SOLVE);
        }
        if (HairTeamAny(solving ? 1u : 0u, groupIndex) == 0u)
        {
            break;
        }
        HairTeamSolveChunks(solving, slotMine, groupIndex);
        const uint rounds = HairTeamSolveRounds();
        uint round;

        // From the root: each point's contact, rows and blocks (its diagonal, the blocks to its parent and grandparent, its right side), its
        // parent's and grandparent's rows and contacts by lane. The diagonal's lower triangle goes in the point's row where HairRodSolve
        // keeps its factor (rigid and previousRigid among them: put back by the last sweep), the rest in its scratch rows.
        for (round = 0u; round < rounds; ++round)
        {
            uint slot;
            uint i;
            bool writes;
            const bool holds = HairTeamSolveTask(round, wave, lane, true, slot, i, writes);
            HairRodContact contact = HairRodNoContact();
            float3 prescribed = float3(0.0f, 0.0f, 0.0f);
            HairRodRows rows = (HairRodRows)0;
            float bendCompliance = 0.0f;
            HairRodParameters p = (HairRodParameters)0;
            if (holds)
            {
                HairTeamColliderShift(slot);
                p = HairTeamSolveParameters(slot);
                float3 normalA;
                float3 normalB;
                HairTeamSolvePoint(guidePoints, simScratch, guideFrames, rodRests, guideRest, slot, i, p, HairTeamReleased(slot), contact, prescribed, normalA,
                    normalB, rows, bendCompliance);
            }
            const uint before1 = lane >= 1u ? lane - 1u : lane;
            const uint before2 = lane >= 2u ? lane - 2u : lane;
            const HairGrad4 previousPoint = HairTeamShuffleGrad(rows.own, before1);
            const HairGrad4 previousParent = HairTeamShuffleGrad(rows.parent, before1);
            const HairGrad4 previous2Point = HairTeamShuffleGrad(rows.own, before2);
            const HairRodContact contact1 = HairTeamShuffleContact(contact, before1);
            const HairRodContact contact2 = HairTeamShuffleContact(contact, before2);
            const float3 prescribed1 = HairTeamShuffle3(prescribed, before1);
            const float3 prescribed2 = HairTeamShuffle3(prescribed, before2);
            if (!writes)
            {
                continue;
            }
            const uint2 pins = gsT_Pins[slot];
            HairBlock4 rowCompliance = HairRodCompliance(bendCompliance, p);
            if (HairRodBit(pins, i) && (i < 3u || HairRodBit(pins, i - 1u)))
            {
                rowCompliance.r2.z = HAIR_ROD_ANCHOR_COMPLIANCE;
                if (i < 4u || HairRodBit(pins, i - 2u))
                {
                    rowCompliance = HairBlock4Diagonal(float4(HAIR_ROD_ANCHOR_COMPLIANCE, HAIR_ROD_ANCHOR_COMPLIANCE, HAIR_ROD_ANCHOR_COMPLIANCE,
                        HAIR_ROD_ANCHOR_COMPLIANCE));
                }
            }
            HairBlock4 diagonal = HairBlock4Add(HairGrad4Outer(rows.own, rows.own, contact), rowCompliance);
            HairBlock4 nearBlock = HairBlock4Zero();
            HairBlock4 farBlock = HairBlock4Zero();
            if (i >= 3u)
            {
                diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.parent, rows.parent, contact1));
                nearBlock = HairGrad4Outer(rows.parent, previousPoint, contact1);
            }
            if (i >= 4u)
            {
                diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.grand, rows.grand, contact2));
                nearBlock = HairBlock4Add(nearBlock, HairGrad4Outer(rows.grand, previousParent, contact2));
                farBlock = HairGrad4Outer(rows.grand, previous2Point, contact2);
            }
            float4 rhs = float4(0.0f, 0.0f, 0.0f, 0.0f) - rows.value - HairGrad4Normal(rows.own, prescribed);
            if (i >= 3u)
            {
                rhs -= HairGrad4Normal(rows.parent, prescribed1);
            }
            if (i >= 4u)
            {
                rhs -= HairGrad4Normal(rows.grand, prescribed2);
            }
            const uint base = gsT_Base[slot];
            HairGuidePoint state = guidePoints[base + i];
            state.scratch0 = diagonal.r0.x;
            state.scratch1 = diagonal.r1.x;
            state.solverSeconds = diagonal.r1.y;
            state.guideState = asuint(diagonal.r2.x);
            state.previousRigid = float3(diagonal.r2.y, diagonal.r3.x, diagonal.r3.y);
            state.rigid = float3(diagonal.r2.z, diagonal.r3.z, diagonal.r3.w);
            guidePoints[base + i] = state;
            const uint row = HairRodScratchSlot(base + i);
            simScratch[row] = nearBlock.r0;
            simScratch[row + 1u] = nearBlock.r1;
            simScratch[row + 2u] = nearBlock.r2;
            simScratch[row + 3u] = nearBlock.r3;
            simScratch[row + 4u] = rhs;
            // (Row 2 of the far block is zero: a point's stretch row does not reach its grandparent.)
            simScratch[row + 6u] = farBlock.r0;
            simScratch[row + 7u] = farBlock.r1;
            simScratch[row + 8u] = farBlock.r3;
        }
        AllMemoryBarrierWithGroupSync();
        // The guide's thread: the block Cholesky elimination from the root (HairFactorRow4).
        if (solving)
        {
            const uint base = t_base;
            HairBlock4 lDiag1 = HairBlock4Diagonal(float4(1.0f, 1.0f, 1.0f, 1.0f));
            HairBlock4 lDiag2 = lDiag1;
            HairBlock4 lBefore1 = HairBlock4Zero();
            float4 y1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
            float4 y2 = y1;
            // Step S13a: each point's inputs are read a point ahead (plain vectors; the same values), so the recurrence does not wait on them.
            uint aheadRow = HairRodScratchSlot(base + 2u);
            float4 aheadD0 = float4(guidePoints[base + 2u].scratch0, guidePoints[base + 2u].scratch1, asfloat(guidePoints[base + 2u].guideState),
                guidePoints[base + 2u].solverSeconds);
            float3 aheadPrevious = guidePoints[base + 2u].previousRigid;
            float3 aheadRigid = guidePoints[base + 2u].rigid;
            float4 aheadN0 = simScratch[aheadRow];
            float4 aheadN1 = simScratch[aheadRow + 1u];
            float4 aheadN2 = simScratch[aheadRow + 2u];
            float4 aheadN3 = simScratch[aheadRow + 3u];
            float4 aheadRhs = simScratch[aheadRow + 4u];
            float4 aheadF0 = simScratch[aheadRow + 6u];
            float4 aheadF1 = simScratch[aheadRow + 7u];
            float4 aheadF3 = simScratch[aheadRow + 8u];
            for (uint i = 2u; i < t_pointCount; ++i)
            {
                const float4 d0 = aheadD0;
                const float3 previousRigid = aheadPrevious;
                const float3 rigid = aheadRigid;
                HairBlock4 nearBlock;
                nearBlock.r0 = aheadN0;
                nearBlock.r1 = aheadN1;
                nearBlock.r2 = aheadN2;
                nearBlock.r3 = aheadN3;
                const float4 rhs = aheadRhs;
                HairBlock4 farBlock;
                farBlock.r0 = aheadF0;
                farBlock.r1 = aheadF1;
                farBlock.r2 = float4(0.0f, 0.0f, 0.0f, 0.0f);
                farBlock.r3 = aheadF3;
                const uint next = min(i + 1u, t_pointCount - 1u);
                aheadRow = HairRodScratchSlot(base + next);
                aheadD0 = float4(guidePoints[base + next].scratch0, guidePoints[base + next].scratch1, asfloat(guidePoints[base + next].guideState),
                    guidePoints[base + next].solverSeconds);
                aheadPrevious = guidePoints[base + next].previousRigid;
                aheadRigid = guidePoints[base + next].rigid;
                aheadN0 = simScratch[aheadRow];
                aheadN1 = simScratch[aheadRow + 1u];
                aheadN2 = simScratch[aheadRow + 2u];
                aheadN3 = simScratch[aheadRow + 3u];
                aheadRhs = simScratch[aheadRow + 4u];
                aheadF0 = simScratch[aheadRow + 6u];
                aheadF1 = simScratch[aheadRow + 7u];
                aheadF3 = simScratch[aheadRow + 8u];
                const uint row = HairRodScratchSlot(base + i);
                HairBlock4 diagonal;
                diagonal.r0 = float4(d0.x, d0.y, d0.z, previousRigid.y);
                diagonal.r1 = float4(d0.y, d0.w, previousRigid.x, previousRigid.z);
                diagonal.r2 = float4(d0.z, previousRigid.x, rigid.x, rigid.y);
                diagonal.r3 = float4(previousRigid.y, previousRigid.z, rigid.y, rigid.z);
                HairBlock4 lNear;
                HairBlock4 lDiag;
                float4 y;
                HairFactorRow4(diagonal, nearBlock, farBlock, rhs, lDiag1, lBefore1, y1, lDiag2, y2, lNear, lDiag, y);
                guidePoints[base + i].scratch0 = lDiag.r0.x;
                guidePoints[base + i].scratch1 = lDiag.r1.x;
                guidePoints[base + i].solverSeconds = lDiag.r1.y;
                guidePoints[base + i].guideState = asuint(lDiag.r2.x);
                guidePoints[base + i].previousRigid = float3(lDiag.r2.y, lDiag.r2.z, lDiag.r3.x);
                guidePoints[base + i].rigid = float3(lDiag.r3.y, lDiag.r3.z, lDiag.r3.w);
                simScratch[row] = lNear.r0;
                simScratch[row + 1u] = lNear.r1;
                simScratch[row + 2u] = lNear.r2;
                simScratch[row + 3u] = lNear.r3;
                simScratch[row + 4u] = y;
                lDiag2 = lDiag1;
                lDiag1 = lDiag;
                lBefore1 = lNear;
                y2 = y1;
                y1 = y;
            }
        }
        AllMemoryBarrierWithGroupSync();
        // The guide's thread: the multipliers from the tip (HairBackRow4), each into its point's fifth scratch row. A point's block to its
        // grandchild is the grandchild's far block as the first round stored it, transposed (step S13b: before, a round of its own worked it
        // out again from the rows).
        if (solving)
        {
            const uint base = t_base;
            const uint n = t_pointCount;
            float4 lambda1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
            float4 lambda2 = lambda1;
            HairBlock4 nearAfter = HairBlock4Zero();
            // (Step S13a: a point ahead, as in the elimination, in plain vectors: HairRodRestA, hairRod.hlsli, has why.)
            const float4 zero = lambda1;
            uint aheadRow = HairRodScratchSlot(base + n - 1u);
            float4 aheadD0 = float4(guidePoints[base + n - 1u].scratch0, guidePoints[base + n - 1u].scratch1, asfloat(guidePoints[base + n - 1u].guideState),
                guidePoints[base + n - 1u].solverSeconds);
            float3 aheadPrevious = guidePoints[base + n - 1u].previousRigid;
            float3 aheadRigid = guidePoints[base + n - 1u].rigid;
            float4 aheadF0 = zero; // the grandchild's far block, rows 0, 1 and 3 (none for the last two points)
            float4 aheadF1 = zero;
            float4 aheadF3 = zero;
            float4 aheadN0 = simScratch[aheadRow];
            float4 aheadN1 = simScratch[aheadRow + 1u];
            float4 aheadN2 = simScratch[aheadRow + 2u];
            float4 aheadN3 = simScratch[aheadRow + 3u];
            float4 aheadY = simScratch[aheadRow + 4u];
            for (uint i = n - 1u; i >= 2u; --i)
            {
                const float4 d0 = aheadD0;
                const float3 previousRigid = aheadPrevious;
                const float3 rigid = aheadRigid;
                HairBlock4 farAfterT; // (the far block transposed: its column 2 is zero)
                farAfterT.r0 = float4(aheadF0.x, aheadF1.x, 0.0f, aheadF3.x);
                farAfterT.r1 = float4(aheadF0.y, aheadF1.y, 0.0f, aheadF3.y);
                farAfterT.r2 = float4(aheadF0.z, aheadF1.z, 0.0f, aheadF3.z);
                farAfterT.r3 = float4(aheadF0.w, aheadF1.w, 0.0f, aheadF3.w);
                HairBlock4 lNear;
                lNear.r0 = aheadN0;
                lNear.r1 = aheadN1;
                lNear.r2 = aheadN2;
                lNear.r3 = aheadN3;
                const float4 yRow = aheadY;
                const uint next = max(i - 1u, 2u);
                aheadRow = HairRodScratchSlot(base + next);
                aheadD0 = float4(guidePoints[base + next].scratch0, guidePoints[base + next].scratch1, asfloat(guidePoints[base + next].guideState),
                    guidePoints[base + next].solverSeconds);
                aheadPrevious = guidePoints[base + next].previousRigid;
                aheadRigid = guidePoints[base + next].rigid;
                const uint farRow = HairRodScratchSlot(base + min(next + 2u, n - 1u));
                aheadF0 = next + 2u < n ? simScratch[farRow + 6u] : zero;
                aheadF1 = next + 2u < n ? simScratch[farRow + 7u] : zero;
                aheadF3 = next + 2u < n ? simScratch[farRow + 8u] : zero;
                aheadN0 = simScratch[aheadRow];
                aheadN1 = simScratch[aheadRow + 1u];
                aheadN2 = simScratch[aheadRow + 2u];
                aheadN3 = simScratch[aheadRow + 3u];
                aheadY = simScratch[aheadRow + 4u];
                const uint row = HairRodScratchSlot(base + i);
                HairBlock4 lDiag;
                lDiag.r0 = float4(d0.x, 0.0f, 0.0f, 0.0f);
                lDiag.r1 = float4(d0.y, d0.w, 0.0f, 0.0f);
                lDiag.r2 = float4(d0.z, previousRigid.x, previousRigid.y, 0.0f);
                lDiag.r3 = float4(previousRigid.z, rigid.x, rigid.y, rigid.z);
                const float4 lambda = HairBackRow4(lDiag, yRow, nearAfter, lambda1, farAfterT, lambda2);
                simScratch[row + 4u] = lambda;
                nearAfter = lNear;
                lambda2 = lambda1;
                lambda1 = lambda;
            }
        }
        AllMemoryBarrierWithGroupSync();
        // Each point's move (its rows' and its child's and grandchild's at it, times their multipliers, by lane), its contact decisions and
        // admissions (HairRodSolve's sweep from the tip, per point), the rigid poses put back.
        for (round = 0u; round < rounds; ++round)
        {
            uint slot;
            uint i;
            bool writes;
            const bool holds = HairTeamSolveTask(round, wave, lane, false, slot, i, writes);
            const uint base = gsT_Base[slot];
            HairRodContact contact = HairRodNoContact();
            HairRodRows rows = (HairRodRows)0;
            float3 prescribed = float3(0.0f, 0.0f, 0.0f);
            float3 normalA = prescribed;
            float3 normalB = prescribed;
            float4 lambda = float4(0.0f, 0.0f, 0.0f, 0.0f);
            HairRodParameters p = (HairRodParameters)0;
            const HairRodReleased released = HairTeamReleased(slot);
            if (holds)
            {
                HairTeamColliderShift(slot);
                p = HairTeamSolveParameters(slot);
                float bendCompliance;
                HairTeamSolvePoint(guidePoints, simScratch, guideFrames, rodRests, guideRest, slot, i, p, released, contact, prescribed, normalA, normalB, rows,
                    bendCompliance);
                lambda = simScratch[HairRodScratchSlot(base + i) + 4u];
            }
            const float3 fromChild = HairTeamShuffle3(HairGrad4Apply(rows.parent, lambda), min(lane + 1u, HAIR_TEAM_WAVE - 1u));
            const float3 fromGrandchild = HairTeamShuffle3(HairGrad4Apply(rows.grand, lambda), min(lane + 2u, HAIR_TEAM_WAVE - 1u));
            if (!writes)
            {
                continue;
            }
            const uint n = gsT_Count[slot];
            const bool lastSolve = (gsT_Flags[slot] & HAIR_TEAM_LAST_SOLVE) != 0u;
            const bool pinned = HairRodBit(gsT_Pins[slot], i);
            const uint colliderMask = gsT_Mask[slot];
            const float frameShare = gsT_Part[slot].x;
            HairGuidePoint state = guidePoints[base + i];
            const uint heldSlot = HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_HELD;
            const float4 heldRow = simScratch[heldSlot];
            float3 movedPoint = float3(0.0f, 0.0f, 0.0f);
            if (i + 2u < n)
            {
                movedPoint += fromGrandchild;
            }
            if (i + 1u < n)
            {
                movedPoint += fromChild;
            }
            movedPoint += HairGrad4Apply(rows.own, lambda);
            const float3 wanted = movedPoint - prescribed;
            uint releases = 0u;
            uint admissions = 0u;
            if (!lastSolve && !pinned && !HairRodBit(released.a, i) && !HairRodBit(released.b, i))
            {
                // Contact admission (step S4c): a collider the point was not on that this solve takes it into is taken in.
                const float3 end = state.position + HairContactFilter(movedPoint, contact) + prescribed;
                uint code = HairRodAdmittedCode(heldRow);
                const uint had = (dot(contact.e0, contact.e0) > 0.5f ? 1u : 0u) + (dot(contact.e1, contact.e1) > 0.5f ? 1u : 0u);
                uint count = had;
                for (uint pending = colliderMask; pending != 0u && count < 2u; pending &= pending - 1u)
                {
                    const uint c = firstbitlow(pending);
                    if (c == (code & 255u) || c == ((code >> 8u) & 255u))
                    {
                        continue;
                    }
                    if (HairColliderFar(c, state.position, p.margin + HAIR_ROD_CONTACT_BAND) && HairColliderFar(c, end, p.margin + HAIR_ROD_CONTACT_BAND))
                    {
                        continue;
                    }
                    float3 normal;
                    float3 surface;
                    float parameter;
                    const HairColliderMotion motion = HairColliderOf(c);
                    if (HairColliderGap(motion, state.position, frameShare, p.margin, normal, surface, parameter) <= HAIR_ROD_CONTACT_BAND ||
                        HairColliderGap(motion, end, frameShare, p.margin, normal, surface, parameter) >= -HAIR_ROD_CONTACT_BAND)
                    {
                        continue;
                    }
                    code = (code & 255u) == HAIR_ROD_NOT_ADMITTED ? (code & 0xFF00u) | c : (code & 255u) | (c << 8u);
                    ++count;
                }
                // Step S10e: a mesh field's second face (HairRodSolve has why).
                for (uint pending = colliderMask; pending != 0u && g_HairFieldFaces && count < 2u && had == 1u && code == HAIR_ROD_ADMITTED_NONE;
                     pending &= pending - 1u)
                {
                    const uint f = firstbitlow(pending);
                    if (gs_HairColliders[f].kind != HAIR_COLLIDER_KIND_FIELD || HairColliderFar(f, state.position, p.margin + HAIR_ROD_CONTACT_BAND))
                    {
                        continue;
                    }
                    const HairColliderMotion motion = HairColliderOf(f);
                    float3 lying;
                    float3 under;
                    float3 surface;
                    float parameter;
                    if (HairColliderGap(motion, state.position, frameShare, p.margin, lying, surface, parameter) > HAIR_ROD_CONTACT_BAND)
                    {
                        continue;
                    }
                    const float endGap = HairColliderGap(motion, end, frameShare, p.margin, under, surface, parameter);
                    if (endGap >= -HAIR_ROD_CONTACT_BAND || dot(lying, under) >= HAIR_ROD_FACE_COSINE)
                    {
                        continue;
                    }
                    simScratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_FACE] = float4(under, endGap - dot(under, end - state.position));
                    code = (code & 0xFF00u) | HAIR_ROD_FACE_ADMITTED;
                    ++count;
                }
                if (count > had)
                {
                    simScratch[heldSlot] = float4(0.0f, 0.0f, 0.0f, -(float)(code + 1u));
                    releases += count - had;
                    admissions += count - had;
                }
            }
            if (!lastSolve)
            {
                bool releaseA;
                bool releaseB;
                HairRodContactRelease(wanted, normalA, normalB, !HairRodBit(released.a, i), !HairRodBit(released.b, i), releaseA, releaseB);
                if (contact.keep == 0.0f && !pinned)
                {
                    releaseA = false; // (a held point: static friction, which is HairSimulateRodCS's)
                    releaseB = false;
                }
                const uint bit = i - 2u;
                if (releaseA && bit < 32u)
                {
                    InterlockedOr(gsT_ReleasedA0[slot], 1u << bit);
                }
                else if (releaseA)
                {
                    InterlockedOr(gsT_ReleasedA1[slot], 1u << (bit & 31u));
                }
                if (releaseB && bit < 32u)
                {
                    InterlockedOr(gsT_ReleasedB0[slot], 1u << bit);
                }
                else if (releaseB)
                {
                    InterlockedOr(gsT_ReleasedB1[slot], 1u << (bit & 31u));
                }
                releases += (releaseA ? 1u : 0u) + (releaseB ? 1u : 0u);
            }
            if (releases != 0u)
            {
                InterlockedAdd(gsT_Releases[slot], releases);
            }
            if (admissions != 0u)
            {
                InterlockedAdd(gsT_Admissions[slot], admissions);
            }
            const bool finite = all(movedPoint == movedPoint);
            const float3 move = finite ? HairContactFilter(movedPoint, contact) + prescribed : float3(0.0f, 0.0f, 0.0f);
            const float reaction = finite ? HairContactReaction(wanted, contact) * HairRodSolveWeight(simScratch, base + i) : 0.0f;
            // (Kept in its first scratch row, free after the elimination, and applied below: a chunk of the guide in a later round still
            // reads the points this one ends on.)
            simScratch[HairRodScratchSlot(base + i)] = float4(move, reaction);
        }
        AllMemoryBarrierWithGroupSync();
        for (round = 0u; round < rounds; ++round)
        {
            uint slot;
            uint i;
            bool writes;
            if (!HairTeamSolveTask(round, wave, lane, false, slot, i, writes) || !writes)
            {
                continue;
            }
            const uint base = gsT_Base[slot];
            const uint row = HairRodScratchSlot(base + i);
            const float4 done = simScratch[row];
            HairGuidePoint state = guidePoints[base + i];
            state.position += done.xyz;
            state.guideBlend += done.w;
            simScratch[row + 4u] = done;
            const float3 restPoint = guideRest[gsT_Rest[slot] + i].xyz;
            state.rigid = HairFollowRoot(HairTeamLoadFollow(simScratch, base, false), restPoint);
            state.previousRigid = HairFollowRoot(HairTeamLoadFollow(simScratch, base, true), restPoint);
            state.scratch0 = 0.0f;
            state.scratch1 = 0.0f;
            state.solverSeconds = gsT_Part[slot].w;
            state.guideState = 0u;
            guidePoints[base + i] = state;
        }
        AllMemoryBarrierWithGroupSync();
        // The guide's thread: what the solve let go of; a solve that let go of any is taken back and taken again.
        bool undo = false;
        if (solving)
        {
            const uint releases = gsT_Releases[slotMine];
            contactAdmissions += gsT_Admissions[slotMine];
            releasedA = uint2(gsT_ReleasedA0[slotMine], gsT_ReleasedA1[slotMine]);
            releasedB = uint2(gsT_ReleasedB0[slotMine], gsT_ReleasedB1[slotMine]);
            ++workSolves;
            workSweeps += 2u;
            if (releases == 0u)
            {
                solving = false;
            }
            else
            {
                contactReleases += releases;
                ++contactResolves;
                ++workSweeps;
                undo = true;
                gsT_Flags[slotMine] |= HAIR_TEAM_UNDO;
            }
        }
        if (HairTeamAny(undo ? 1u : 0u, groupIndex) != 0u)
        {
            // HairRodUndoSolve per point (no point is held by static friction here).
            for (round = 0u; round < rounds; ++round)
            {
                uint slot;
                uint i;
                bool writes;
                if (!HairTeamSolveTask(round, wave, lane, false, slot, i, writes) || !writes || (gsT_Flags[slot] & HAIR_TEAM_UNDO) == 0u)
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const float4 done = simScratch[HairRodScratchSlot(base + i) + 4u];
                guidePoints[base + i].position = guidePoints[base + i].position - done.xyz;
                guidePoints[base + i].guideBlend -= done.w;
            }
            AllMemoryBarrierWithGroupSync();
        }
    }
}

// One step of the frames' update (HairRodUpdateFrames, step S10c) for every HAIR_TEAM_FRAMES guide: each frame carried and its terms (its
// bend's twist load, its joint's coupling and residual) by the threads; the tridiagonal recurrences on the guide's thread; the frames
// turned by the threads; with HAIR_TEAM_SEARCH, the line search's energies (terms by the threads, summed in order on the guide's
// thread) and the frames turned back by its share. Returns, on a guide's thread, the largest turn (times the share), as
// HairRodUpdateFrames does. Every thread calls it.
float HairTeamFramesStep(uint taskRounds, uint groupIndex, bool framing, inout uint energySweeps, RWStructuredBuffer<HairGuidePoint> guidePoints,
    RWStructuredBuffer<float4> frames, RWStructuredBuffer<float4> simScratch, StructuredBuffer<HairGuideRodRest> rests, StructuredBuffer<float4> restPoints)
{
    uint t0;
    // Each frame k >= 1 carried onto its segment (and kept so), with its segment's direction (third scratch row).
    for (t0 = 0u; t0 < taskRounds; ++t0)
    {
        uint slot;
        uint k;
        if (!HairTeamTask(t0, groupIndex, false, slot, k) || (gsT_Flags[slot] & HAIR_TEAM_FRAMES) == 0u || k < 1u || k + 2u > gsT_Count[slot])
        {
            continue;
        }
        const uint base = gsT_Base[slot];
        const uint rest = gsT_Rest[slot];
        const float3 restDirection = HairSfNormalize(restPoints[rest + k + 1u].xyz - restPoints[rest + k].xyz, gsT_Fallback[slot].xyz);
        float3 direction;
        const HairQuat carried = HairRodCarried(frames, base + k, restDirection, guidePoints[base + k].position, guidePoints[base + k + 1u].position, direction);
        HairRodStoreFrame(frames, base + k, 0u, carried);
        simScratch[HairRodScratchSlot(base + k) + 2u] = float4(direction, 0.0f);
    }
    AllMemoryBarrierWithGroupSync();
    // Step S13b (hair.sim team_parallel bit 2): when a guide fits a wave, the step is one round a wave of guides and no recurrence on the
    // guide's thread: each lane frame k = j + 1's terms (as below), the tridiagonal of the turns solved across the guide's lanes
    // (HairTeamCyclicSolve: row k is (b_k + c_k + c_k+1) t_k - c_k t_k-1 - c_k+1 t_k+1 = f_k - c_k r_k + c_k+1 r_k+1, with frame 0 held),
    // the frame turned (and the root frame by the guide's first lane); the guide's largest turn from its lanes (HairTeamWaveMax).
    const bool framesInWave = HAIR_TEAM_PARALLEL_FRAMES && HairTeamWaveFits();
    if (framesInWave)
    {
        const uint steps = HairTeamWaveSteps();
        const uint rounds = HairTeamWaveRounds();
        const uint wave = groupIndex / HAIR_TEAM_WAVE;
        const uint lane = groupIndex % HAIR_TEAM_WAVE;
        for (uint round = 0u; round < rounds; ++round)
        {
            uint slot;
            uint j;
            uint first;
            const bool listed = HairTeamWaveTask(round, wave, lane, slot, j, first);
            const uint n = listed ? gsT_Count[slot] : 0u;
            const bool active = listed && (gsT_Flags[slot] & HAIR_TEAM_FRAMES) != 0u && j + 3u <= n; // frame j + 1 <= n - 2
            const uint k = j + 1u;
            const uint base = gsT_Base[slot];
            const uint rest = gsT_Rest[slot];
            const float3 fallback = gsT_Fallback[slot].xyz;
            float4 terms = float4(0.0f, 0.0f, 0.0f, 0.0f); // its bend's twist load (stiffness, force), its joint's coupling and residual
            float3 restDirection = float3(0.0f, 0.0f, 0.0f);
            HairQuat carried = HairQuatIdentity();
            if (active)
            {
                const HairRodParameters p = HairTeamFramesParameters(slot);
                const float3 restBefore = restPoints[rest + k - 1u].xyz;
                const float3 restAt = restPoints[rest + k].xyz;
                const float3 restAfter = restPoints[rest + k + 1u].xyz;
                const float3 xBefore = guidePoints[base + k - 1u].position;
                const float3 xAt = guidePoints[base + k].position;
                const float3 xAfter = guidePoints[base + k + 1u].position;
                restDirection = HairSfNormalize(restAfter - restAt, fallback);
                const float3 restDirectionBefore = HairSfNormalize(restAt - restBefore, fallback);
                carried = HairRodLoadFrame(frames, base + k, 0u);
                const float3 direction = simScratch[HairRodScratchSlot(base + k) + 2u].xyz;
                HairQuat carriedBefore;
                if (k == 1u)
                {
                    const HairQuat root = HairQuatMake(gsT_Root[slot].xyz, gsT_Root[slot].w);
                    carriedBefore = HairRodRootFrame(root, restDirectionBefore, HairSfNormalizeOrTurned(xAt - xBefore, root, restDirectionBefore));
                }
                else
                {
                    carriedBefore = HairRodLoadFrame(frames, base + k - 1u, 0u);
                }
                HairRodTwistLoad load;
                load.force = 0.0f;
                load.stiffness = 0.0f;
                if (k + 2u < n)
                {
                    const float3 restOffset = (restPoints[rest + k + 2u].xyz - restAfter) * p.scale;
                    const float compliance = HairRodBendComplianceOf(p.bendCompliance, length(restOffset), p.materialLength) / HairRodStiffness(rests[rest + k + 2u]);
                    const float3 goal = HairQuatRotate(carried, restOffset + HairRodRestShift(rests[rest + k + 2u].bend, compliance, p.forceScale, length(restOffset)));
                    load = HairRodBendTwistLoad(direction, goal, guidePoints[base + k + 2u].position - xAfter, length(restOffset), compliance, true);
                }
                const float segmentLength = length(restAfter - restAt) * p.scale;
                const float twistCompliance = HairRodTwistCompliance(HairRodBendComplianceOf(p.bendCompliance, segmentLength, p.materialLength) / HairRodStiffness(rests[rest + k + 1u]),
                    p.twistRatio, segmentLength);
                const float coupling = HairRodFoldWeight(xAt - xBefore, xAfter - xAt, HAIR_ROD_FOLD_GUARD_SMALL) / twistCompliance;
                const float residual = HairRodTwistAngle(carriedBefore, restDirectionBefore, carried, restDirection, direction) -
                    HairRodRestTwist(rests[rest + k + 1u].twist * p.scale, twistCompliance, p.forceScale);
                terms = float4(load.stiffness, load.force, coupling, residual);
            }
            const float couplingAfter = WaveReadLaneAt(terms.z, min(lane + 1u, HAIR_TEAM_WAVE - 1u));
            const float residualAfter = WaveReadLaneAt(terms.w, min(lane + 1u, HAIR_TEAM_WAVE - 1u));
            const bool hasAfter = k + 2u < n; // (frame k + 1 is the guide's)
            const uint2 pins = gsT_Pins[slot];
            const bool heldFrame = (k <= 1u || HairRodBit(pins, k)) && HairRodBit(pins, k + 1u);
            float a = 0.0f;
            float b = 1.0f;
            float c = 0.0f;
            float d = 0.0f;
            if (active)
            {
                a = k > 1u ? 0.0f - terms.z : 0.0f;
                b = terms.x + terms.z + (hasAfter ? couplingAfter : 0.0f) + (heldFrame ? 1.0e30f : 0.0f);
                c = hasAfter ? 0.0f - couplingAfter : 0.0f;
                d = terms.y - terms.z * terms.w + (hasAfter ? couplingAfter * residualAfter : 0.0f);
            }
            float turn = HairTeamCyclicSolve(a, b, c, d, lane, steps);
            turn = active && turn == turn ? turn : 0.0f;
            const float largestTurn = HairTeamWaveMax(abs(turn), lane, j, first, steps);
            if (!active)
            {
                continue;
            }
            guidePoints[base + k].scratch1 = turn;
            const float3 directionAt = HairSfNormalizeOrTurned(guidePoints[base + k + 1u].position - guidePoints[base + k].position, carried, restDirection);
            HairRodStoreFrame(frames, base + k, 0u, HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(directionAt, turn), carried)));
            if (j == 0u)
            {
                // The root frame onto its segment, and the guide's largest turn and search.
                const HairQuat root = HairQuatMake(gsT_Root[slot].xyz, gsT_Root[slot].w);
                const float3 rootRest = HairSfNormalize(restPoints[rest + 1u].xyz - restPoints[rest].xyz, fallback);
                HairRodStoreFrame(frames, base, 0u, HairRodRootFrame(root, rootRest,
                    HairSfNormalizeOrTurned(guidePoints[base + 1u].position - guidePoints[base].position, root, rootRest)));
                gsT_Largest[slot] = largestTurn;
                if (largestTurn > HAIR_ROD_FRAMES_SEARCH_ABOVE)
                {
                    InterlockedOr(gsT_Flags[slot], HAIR_TEAM_SEARCH);
                }
                else
                {
                    InterlockedAnd(gsT_Flags[slot], ~HAIR_TEAM_SEARCH);
                }
            }
        }
    }
    // Each frame's terms (HairRodUpdateFrames' sweep from the tip): its bend's twist load, its joint's coupling and residual.
    for (t0 = 0u; t0 < (framesInWave ? 0u : taskRounds); ++t0)
    {
        uint slot;
        uint k;
        if (!HairTeamTask(t0, groupIndex, false, slot, k) || (gsT_Flags[slot] & HAIR_TEAM_FRAMES) == 0u || k < 1u || k + 2u > gsT_Count[slot])
        {
            continue;
        }
        const uint base = gsT_Base[slot];
        const uint rest = gsT_Rest[slot];
        const uint n = gsT_Count[slot];
        const float3 fallback = gsT_Fallback[slot].xyz;
        const HairRodParameters p = HairTeamFramesParameters(slot);
        const float3 restBefore = restPoints[rest + k - 1u].xyz;
        const float3 restAt = restPoints[rest + k].xyz;
        const float3 restAfter = restPoints[rest + k + 1u].xyz;
        const float3 xBefore = guidePoints[base + k - 1u].position;
        const float3 xAt = guidePoints[base + k].position;
        const float3 xAfter = guidePoints[base + k + 1u].position;
        const float3 restDirection = HairSfNormalize(restAfter - restAt, fallback);
        const float3 restDirectionBefore = HairSfNormalize(restAt - restBefore, fallback);
        const HairQuat carried = HairRodLoadFrame(frames, base + k, 0u);
        const float3 direction = simScratch[HairRodScratchSlot(base + k) + 2u].xyz;
        HairQuat carriedBefore;
        if (k == 1u)
        {
            const HairQuat root = HairQuatMake(gsT_Root[slot].xyz, gsT_Root[slot].w);
            carriedBefore = HairRodRootFrame(root, restDirectionBefore, HairSfNormalizeOrTurned(xAt - xBefore, root, restDirectionBefore));
        }
        else
        {
            carriedBefore = HairRodLoadFrame(frames, base + k - 1u, 0u);
        }
        HairRodTwistLoad load;
        load.force = 0.0f;
        load.stiffness = 0.0f;
        if (k + 2u < n)
        {
            const float3 restOffset = (restPoints[rest + k + 2u].xyz - restAfter) * p.scale;
            const float compliance = HairRodBendComplianceOf(p.bendCompliance, length(restOffset), p.materialLength) / HairRodStiffness(rests[rest + k + 2u]);
            const float3 goal = HairQuatRotate(carried, restOffset + HairRodRestShift(rests[rest + k + 2u].bend, compliance, p.forceScale, length(restOffset)));
            load = HairRodBendTwistLoad(direction, goal, guidePoints[base + k + 2u].position - xAfter, length(restOffset), compliance, true);
        }
        const float segmentLength = length(restAfter - restAt) * p.scale;
        const float twistCompliance = HairRodTwistCompliance(HairRodBendComplianceOf(p.bendCompliance, segmentLength, p.materialLength) / HairRodStiffness(rests[rest + k + 1u]),
            p.twistRatio, segmentLength);
        const float coupling = HairRodFoldWeight(xAt - xBefore, xAfter - xAt, HAIR_ROD_FOLD_GUARD_SMALL) / twistCompliance;
        const float residual = HairRodTwistAngle(carriedBefore, restDirectionBefore, carried, restDirection, direction) -
            HairRodRestTwist(rests[rest + k + 1u].twist * p.scale, twistCompliance, p.forceScale);
        simScratch[HairRodScratchSlot(base + k) + 3u] = float4(load.stiffness, load.force, coupling, residual);
    }
    AllMemoryBarrierWithGroupSync();
    // The guide's thread: the elimination from the tip and each frame's turn from the root (HairRodUpdateFrames' recurrences).
    float largest = 0.0f;
    if (framing && framesInWave)
    {
        largest = gsT_Largest[groupIndex];
    }
    if (framing && !framesInWave)
    {
        const uint slot = groupIndex;
        const uint base = t_base;
        const uint last = t_pointCount - 2u;
        float nextCoupling = 0.0f;
        float nextResidual = 0.0f;
        float nextPivot = 1.0f;
        float nextReduced = 0.0f;
        const uint2 pins = gsT_Pins[groupIndex];
        uint j;
        for (uint top = last; top >= 1u; top = top > HAIR_TEAM_BATCH ? top - HAIR_TEAM_BATCH : 0u)
        {
            float4 batch[HAIR_TEAM_BATCH];
            [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
            {
                batch[j] = simScratch[HairRodScratchSlot(base + (top > j ? top - j : 1u)) + 3u];
            }
            [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
            {
                const uint k = top - j;
                if (top > j)
                {
                    const float4 terms = batch[j];
                    const bool heldFrame = (k <= 1u || HairRodBit(pins, k)) && HairRodBit(pins, k + 1u);
                    const float pivot = terms.x + terms.z + nextCoupling + (heldFrame ? 1.0e30f : 0.0f) - (k < last ? nextCoupling * nextCoupling / nextPivot : 0.0f);
                    const float reduced = terms.y - terms.z * terms.w + nextCoupling * nextResidual + (k < last ? nextCoupling * nextReduced / nextPivot : 0.0f);
                    guidePoints[base + k].scratch0 = pivot;
                    guidePoints[base + k].scratch1 = reduced;
                    nextCoupling = terms.z;
                    nextResidual = terms.w;
                    nextPivot = pivot;
                    nextReduced = reduced;
                }
            }
        }
        float turn = 0.0f;
        for (uint first = 1u; first <= last; first += HAIR_TEAM_BATCH)
        {
            float3 batch[HAIR_TEAM_BATCH]; // coupling, reduced right side, pivot
            [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
            {
                const uint k = min(first + j, last);
                batch[j] = float3(simScratch[HairRodScratchSlot(base + k) + 3u].z, guidePoints[base + k].scratch1, guidePoints[base + k].scratch0);
            }
            [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
            {
                const uint k = first + j;
                if (k <= last)
                {
                    turn = (batch[j].y + batch[j].x * turn) / batch[j].z;
                    turn = turn == turn ? turn : 0.0f;
                    largest = max(largest, abs(turn));
                    guidePoints[base + k].scratch1 = turn;
                }
            }
        }
        gsT_Flags[slot] = largest > HAIR_ROD_FRAMES_SEARCH_ABOVE ? gsT_Flags[slot] | HAIR_TEAM_SEARCH : gsT_Flags[slot] & ~HAIR_TEAM_SEARCH;
    }
    AllMemoryBarrierWithGroupSync();
    // Every frame turned (the root's turned onto its segment).
    for (t0 = 0u; t0 < (framesInWave ? 0u : taskRounds); ++t0)
    {
        uint slot;
        uint k;
        if (!HairTeamTask(t0, groupIndex, false, slot, k) || (gsT_Flags[slot] & HAIR_TEAM_FRAMES) == 0u || k + 2u > gsT_Count[slot])
        {
            continue;
        }
        const uint base = gsT_Base[slot];
        const uint rest = gsT_Rest[slot];
        const float3 fallback = gsT_Fallback[slot].xyz;
        const float3 restDirection = HairSfNormalize(restPoints[rest + k + 1u].xyz - restPoints[rest + k].xyz, fallback);
        if (k == 0u)
        {
            const HairQuat root = HairQuatMake(gsT_Root[slot].xyz, gsT_Root[slot].w);
            HairRodStoreFrame(frames, base, 0u, HairRodRootFrame(root, restDirection,
                HairSfNormalizeOrTurned(guidePoints[base + 1u].position - guidePoints[base].position, root, restDirection)));
            continue;
        }
        const HairQuat carriedAt = HairRodLoadFrame(frames, base + k, 0u);
        const float3 directionAt = HairSfNormalizeOrTurned(guidePoints[base + k + 1u].position - guidePoints[base + k].position, carriedAt, restDirection);
        HairRodStoreFrame(frames, base + k, 0u, HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(directionAt, guidePoints[base + k].scratch1), carriedAt)));
    }
    // The line search (step S10c): the energy before the step and at it, then at half the step while it is higher.
    float share = 1.0f;
    if (HairTeamAny(framing && (gsT_Flags[groupIndex] & HAIR_TEAM_SEARCH) != 0u ? 1u : 0u, groupIndex) == 0u)
    {
        return largest;
    }
    bool searching = framing && (gsT_Flags[groupIndex] & HAIR_TEAM_SEARCH) != 0u;
    float before = 0.0f;
    float now = 0.0f;
    for (uint halving = 0u;; ++halving)
    {
        // The terms: at shares -1 and 0 first, then at share - 1.
        for (t0 = 0u; t0 < taskRounds; ++t0)
        {
            uint slot;
            uint k;
            if (!HairTeamTask(t0, groupIndex, false, slot, k) || (gsT_Flags[slot] & HAIR_TEAM_SEARCH) == 0u || k < 1u || k + 2u > gsT_Count[slot])
            {
                continue;
            }
            const HairRodParameters p = HairTeamFramesParameters(slot);
            const uint base = gsT_Base[slot];
            const uint rest = gsT_Rest[slot];
            const uint n = gsT_Count[slot];
            const float3 fallback = gsT_Fallback[slot].xyz;
            const float trial = gsT_Trial[slot];
            const float2 a = HairTeamFramesEnergy(guidePoints, frames, rests, restPoints, base, rest, n, k, p, fallback, halving == 0u ? -1.0f : trial - 1.0f);
            const float2 b = halving == 0u ? HairTeamFramesEnergy(guidePoints, frames, rests, restPoints, base, rest, n, k, p, fallback, 0.0f) : float2(0.0f, 0.0f);
            simScratch[HairRodScratchSlot(base + k) + 4u] = float4(a, b);
        }
        AllMemoryBarrierWithGroupSync();
        if (searching)
        {
            float first = 0.0f;
            float second = 0.0f;
            for (uint k = 1u; k + 1u < t_pointCount; ++k)
            {
                const float4 terms = simScratch[HairRodScratchSlot(t_base + k) + 4u];
                first += terms.x;
                first += terms.y;
                second += terms.z;
                second += terms.w;
            }
            if (halving == 0u)
            {
                before = first;
                now = second;
                energySweeps += 2u;
            }
            else
            {
                now = first;
                ++energySweeps;
            }
            if (halving < HAIR_ROD_FRAMES_SEARCH_HALVINGS && now > before * (1.0f + HAIR_ROD_FRAMES_SEARCH_TOLERANCE))
            {
                share *= 0.5f;
                gsT_Trial[groupIndex] = share;
            }
            else
            {
                searching = false;
                gsT_Flags[groupIndex] &= ~HAIR_TEAM_SEARCH;
                gsT_Trial[groupIndex] = share;
            }
        }
        if (HairTeamAny(searching ? 1u : 0u, groupIndex) == 0u)
        {
            break;
        }
    }
    // The frames turned back to the share taken.
    for (t0 = 0u; t0 < taskRounds; ++t0)
    {
        uint slot;
        uint k;
        if (!HairTeamTask(t0, groupIndex, false, slot, k) || (gsT_Flags[slot] & HAIR_TEAM_FRAMES) == 0u || gsT_Trial[slot] >= 1.0f || k < 1u ||
            k + 2u > gsT_Count[slot])
        {
            continue;
        }
        const uint base = gsT_Base[slot];
        const uint rest = gsT_Rest[slot];
        const float3 fallback = gsT_Fallback[slot].xyz;
        const HairQuat frame = HairRodLoadFrame(frames, base + k, 0u);
        const float3 direction = HairSfNormalize(guidePoints[base + k + 1u].position - guidePoints[base + k].position,
            HairQuatRotate(frame, HairSfNormalize(restPoints[rest + k + 1u].xyz - restPoints[rest + k].xyz, fallback)));
        HairRodStoreFrame(frames, base + k, 0u, HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction, guidePoints[base + k].scratch1 * (gsT_Trial[slot] - 1.0f)), frame)));
    }
    AllMemoryBarrierWithGroupSync();
    return largest * share;
}

void HairSimulateTeam(uint3 groupId, uint groupIndex)
{
    if (groupIndex < HAIR_TEAM_GUIDES)
    {
        gsT_Flags[groupIndex] = 0u;
    }
    if (groupIndex == 0u)
    {
        gsT_Word[0] = 0u;
        gsT_Word[1] = 0u;
        gsT_Word[2] = 0u;
        gsT_Word[3] = 0u;
    }
    HairTeamPreGather(groupId, groupIndex); // step S16b
    const bool live = HairTeamBegin(groupId, groupIndex);

    // What every thread works with (its group's instance).
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    RWStructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    RWStructuredBuffer<float4> simScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH];
    RWStructuredBuffer<float4> guideFrames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES];
    StructuredBuffer<HairGuideRodRest> rodRests = ResourceDescriptorHeap[HAIR_GUIDE_ROD_REST];
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    RWStructuredBuffer<uint> simTrace = ResourceDescriptorHeap[HAIR_SIM_TRACE];
    // (Step S13a: the frame's and the instance's rows are read again where the parts use them, not kept in registers across the parts.)
    const uint instanceIndex = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x].instanceIndex;
    const HairInstanceGPU instanceStart = instances[instanceIndex];
    const HairSimFrameGPU simStart = simFrame[0];
    g_HairScratchShift = instanceStart.simScratchBase - instanceStart.guidePointBase;
    g_HairFieldFaces = (simStart.testFlags & HAIR_SIM_TEST_FIELD_FACES) != 0u;
    g_HairDragInSolve = false; // (the physical drag is HairSimulateRodCS's)
    const uint colliderCount = min(instanceStart.colliderListCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    const bool advance = simStart.stepCount != 0u;
    const float shapeCompliance = simStart.shapeCompliance;
    const bool goalOutside = (simStart.testFlags & HAIR_SIM_TEST_GOAL_OUTSIDE) != 0u;
    const bool countTunnels = (simStart.testFlags & HAIR_SIM_TEST_COUNT_TUNNELS) != 0u && advance;
    const bool framesSettle = (simStart.testFlags & HAIR_SIM_TEST_FRAMES_SETTLE) != 0u; // step S16b, rod_frames_settle
    const bool stretchSkip = (simStart.testFlags & HAIR_SIM_TEST_STRETCH_SKIP) != 0u;  // step S16b, rod_stretch_skip
    const uint slotMine = groupIndex;
    bool running = live && t_substepCount != 0u;
    AllMemoryBarrierWithGroupSync();
    const bool headPosed = gsT_HeadPosed != 0u;

    // The parts. Each guide's thread decides its part; every thread works on the parts' points.
    for (;;)
    {
        if (running)
        {
            running = t_guarded ? t_tick < t_tickTotal : t_substep < t_substepCount;
        }
        HairTeamList(running, slotMine, t_pointCount, groupIndex);
        if (gsT_ListCount == 0u)
        {
            break;
        }
        // (A part of many guides keeps the serial sweeps on each guide's thread: the lanes are busy with the points anyway, and the
        // cooperative sweeps' rounds, barriers and recomputed rows cost more than they hide; HAIR_TEAM_COOPERATIVE.)
        bool cooperative = gsT_ListCount <= HAIR_TEAM_COOPERATIVE;

        // The part's start (the guide's thread; HairSimulate's loop head).
        uint tickEnd = 0u;
        float frameShare = 0.0f;
        bool lastSubstep = false;
        float previousFrameShare = 0.0f;
        float substepDivisor = 1.0f;
        HairQuat substepRoot = HairQuatIdentity();
        uint decide = 0u;
        if (groupIndex < HAIR_TEAM_GUIDES && !running)
        {
            gsT_Flags[slotMine] = 0u;
        }
        if (running)
        {
            const bool guarded = t_guarded;
            tickEnd = t_tick + t_ticks;
            frameShare = guarded ? (float)tickEnd / (float)t_tickTotal : (float)(t_substep + 1u) / (float)t_substepCount;
            lastSubstep = guarded ? tickEnd == t_tickTotal : t_substep + 1u == t_substepCount;
            substepDivisor = guarded ? (float)t_tickTotal / (float)t_ticks : (float)max(t_substepCount, 1u);
            if (guarded)
            {
                t_substepSeconds = t_guardFrameSeconds * ((float)t_ticks / (float)t_tickTotal);
                t_dragShare = 1.0f - exp(-t_drag * t_substepSeconds);
                t_alongDragShare = 1.0f - exp(-0.5f * t_drag * t_substepSeconds);
                const HairSimFrameGPU sim = simFrame[0];
                t_gravityStep = sim.gravity * (t_substepSeconds * t_substepSeconds);
                t_stretchCompliance = sim.stretchCompliance / (t_substepSeconds * t_substepSeconds);
                t_carried = (1.0f - saturate(sim.inertiaScale)) * ((float)t_ticks / (float)t_tickTotal);
                ++t_workSweeps; // (the kept state: below, by every thread)
                t_slideSaved = t_slide;
                t_airTakenSaved = t_airTakenSteps;
            }
            const float simTime = simFrame[0].time;
            const float time = guarded ? simTime + t_guardFrameSeconds * ((float)tickEnd / (float)t_tickTotal)
                                       : simTime + (float)(t_substep + 1u) * t_substepSeconds;
            previousFrameShare = guarded ? (float)t_tick / (float)t_tickTotal : (float)t_substep / (float)t_substepCount;
            const HairRodPose headPose = HairRodPoseLerp(HairTeamHeadStart(slotMine), HairTeamHeadEnd(), frameShare);
            substepRoot = HairQuatNlerp(HairTeamLoadRootRotation(simScratch, t_base, true), HairTeamLoadRootRotation(simScratch, t_base, false), frameShare);
            const bool forecast = guarded && t_advance && t_ticks > HAIR_ROD_GUARD_FORECAST_TICKS &&
                HairRodGuardMayHalve(t_guardSplits + t_guardRetries, t_guardFutile, t_askedSubsteps);
            gsT_Flags[slotMine] = HAIR_TEAM_RUN | (guarded ? HAIR_TEAM_GUARDED : 0u) | (lastSubstep ? HAIR_TEAM_LAST : 0u) |
                (forecast ? HAIR_TEAM_FORECAST : 0u);
            gsT_Part[slotMine] = float4(frameShare, previousFrameShare, substepDivisor, t_substepSeconds);
            gsT_Drag[slotMine] = float4(t_dragShare, t_alongDragShare, t_carried, time);
            gsT_PoseR[slotMine] = float4(headPose.rotation.v, headPose.rotation.w);
            gsT_PoseT[slotMine] = float4(headPose.translation, headPose.scale);
            gsT_Root[slotMine] = float4(substepRoot.v, substepRoot.w);
            gsT_Split[slotMine] = 0u;
            decide = forecast ? HAIR_TEAM_ANY_FORECAST : 0u;
        }
        decide = HairTeamAny(decide, groupIndex);
        const uint taskRounds = (gsT_ListCount * gsT_Stride + HAIR_TEAM_THREADS - 1u) / HAIR_TEAM_THREADS;
        uint t0;

        // 1. Every point: the guard's kept state, the kinematic points and the pins (HairSimulate's steps 1 and S7's).
        for (t0 = 0u; t0 < taskRounds; ++t0)
        {
            uint slot;
            uint i;
            if (!HairTeamTask(t0, groupIndex, false, slot, i))
            {
                continue;
            }
            const uint base = gsT_Base[slot];
            const uint n = gsT_Count[slot];
            const uint flags = gsT_Flags[slot];
            HairGuidePoint state = guidePoints[base + i];
            if ((flags & HAIR_TEAM_GUARDED) != 0u)
            {
                const uint keep = HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD;
                simScratch[keep] = float4(state.position, state.solverSeconds);
                simScratch[keep + 1u] = float4(state.solverPrevious, state.guideBlend);
                simScratch[keep + 2u] = i + 1u < n ? guideFrames[2u * (base + i)] : float4(0.0f, 0.0f, 0.0f, 1.0f);
            }
            const float4 part = gsT_Part[slot];
            const float share = part.x;
            const bool last = (flags & HAIR_TEAM_LAST) != 0u;
            const HairRodPose headStart = HairTeamHeadStart(slot);
            const HairRodPose headEnd = HairTeamHeadEnd();
            const HairRodPose headPose = HairTeamHeadPose(slot);
            if (i < 2u)
            {
                state.solverPrevious = state.position;
                state.position = headPosed ? (!last ? HairRodPosePoint(headStart, headEnd, headPose, state.previousPosition, state.rigid, share) : state.rigid)
                                           : lerp(state.previousPosition, state.rigid, share);
                guidePoints[base + i] = state;
                continue;
            }
            const uint2 pins = gsT_Pins[slot];
            if (!HairRodBit(pins, i))
            {
                continue;
            }
            const float3 rootShift = gsT_Shift[slot].xyz;
            state.solverPrevious = state.position;
            if (HairRodBit(gsT_Covered[slot], i))
            {
                // Step S11a: a covered point keeps its offset from its rigid pose on the root's frame.
                const float3 coverEnd = HairCoverEnd(state, state.previousPosition, rootShift, headStart, headEnd, headPosed);
                state.position = headPosed ? (!last ? HairRodPosePoint(headStart, headEnd, headPose, state.previousPosition, coverEnd, share) : coverEnd)
                                           : lerp(state.previousPosition, coverEnd, share);
                state.solverSeconds = part.w;
                guidePoints[base + i] = state;
                continue;
            }
            if (HairRodBit(gsT_CoverPins[slot], i))
            {
                // Step S11e: a point a cover pins, along its carrier's pose path.
                HairTeamColliderShift(slot);
                const HairInstanceGPU instance = instances[instanceIndex];
                const uint coverPhase = n >= 3u && instance.coverPinBase != HAIR_INVALID_INDEX &&
                    (instance.coverSlot < colliderCount || (instance.coverFlags & HAIR_COVER_RELEASE) != 0u) ? instance.coverFlags & HAIR_COVER_PHASES : 0u;
                HairRodPose coverStart;
                HairRodPose coverEnd;
                bool coverPosed;
                bool coverMoved;
                HairTeamCover(instance, colliderCount, rootShift, coverStart, coverEnd, coverPosed, coverMoved);
                const float3 pinEnd = HairCoverPinEnd(instance, coverPhase, state, coverStart, coverEnd, coverMoved, instance.coverSlot < colliderCount,
                    rootShift, headStart, headEnd, headPosed);
                if (last)
                {
                    state.position = pinEnd;
                }
                else if (coverPhase != HAIR_COVER_HELD)
                {
                    state.position = headPosed ? HairRodPosePoint(headStart, headEnd, headPose, state.previousPosition, pinEnd, share)
                                               : lerp(state.previousPosition, pinEnd, share);
                }
                else if (coverPosed)
                {
                    state.position = HairRodPosePoint(coverStart, coverEnd, HairRodPoseLerp(coverStart, coverEnd, share), state.previousPosition, pinEnd, share);
                }
                else
                {
                    state.position = lerp(state.previousPosition, pinEnd, share);
                }
                state.solverSeconds = part.w;
                guidePoints[base + i] = state;
                continue;
            }
            state.position = headPosed ? HairRodPosePoint(headStart, headEnd, headPose, state.previousRigid + rootShift, state.rigid, share)
                                       : lerp(state.previousRigid + rootShift, state.rigid, share);
            state.solverSeconds = part.w;
            guidePoints[base + i] = state;
        }
        AllMemoryBarrierWithGroupSync();

        // 2r. The integration (each point's parent as the substep starts: read before it moves). Step S13c: each thread takes a run of
        //     taskRounds consecutive tasks, a guide's points from the tip, so a point's parent is the next task of the same run, read before
        //     the run's thread moves it; only the run's last task's parent (the next run's first) is read before the one barrier (S12d's
        //     rounds of HAIR_TEAM_THREADS tasks took a barrier each).
        if (advance)
        {
            const uint runFirst = groupIndex * taskRounds;
            float3 runLastParent = float3(0.0f, 0.0f, 0.0f);
            {
                uint slot;
                uint i;
                if (taskRounds != 0u && HairTeamTaskAt(runFirst + taskRounds - 1u, true, slot, i) && i >= 2u && !HairRodBit(gsT_Pins[slot], i))
                {
                    const HairGuidePoint parent = guidePoints[gsT_Base[slot] + i - 1u];
                    runLastParent = i == 2u || HairRodBit(gsT_Pins[slot], i - 1u) ? parent.solverPrevious : parent.position;
                }
            }
            AllMemoryBarrierWithGroupSync();
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTaskAt(runFirst + t0, true, slot, i) || i < 2u || HairRodBit(gsT_Pins[slot], i))
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                float3 parentPosition = runLastParent;
                if (t0 + 1u < taskRounds)
                {
                    const HairGuidePoint parent = guidePoints[base + i - 1u];
                    parentPosition = i == 2u || HairRodBit(gsT_Pins[slot], i - 1u) ? parent.solverPrevious : parent.position;
                }
                const float4 part = gsT_Part[slot];
                const float4 dragPart = gsT_Drag[slot];
                const float substepSeconds = part.w;
                const HairSimFrameGPU sim = simFrame[0];
                const HairAirSource airSource = HairMakeAirSource(sim, HAIR_WIND_FRAME, instanceIndex);
                const float3 rootStep = guidePoints[base].position - guidePoints[base].solverPrevious;
                const float limit = sim.maxSpeed * substepSeconds;
                HairGuidePoint state = guidePoints[base + i];
                float3 step = state.solverSeconds > 0.0f
                    ? (state.position - state.solverPrevious) * (substepSeconds / state.solverSeconds)
                    : float3(0.0f, 0.0f, 0.0f);
                const float3 tangent = HairSafeNormalize(state.position - parentPosition, gsT_Fallback[slot].xyz);
                const float3 air = HairAirVelocity(sim, airSource, state.position, dragPart.w, part.x);
                const float3 relative = air * substepSeconds - step;
                const float3 relativeAlong = tangent * dot(relative, tangent);
                step += (relative - relativeAlong) * dragPart.x + relativeAlong * dragPart.y;
                const float3 relativeStep = step - rootStep;
                const float relativeLength = length(relativeStep);
                if (sim.maxSpeed > 0.0f && relativeLength > limit)
                {
                    step = rootStep + relativeStep * (limit / relativeLength);
                    InterlockedAdd(gsT_Clamped[slot], 1u);
                }
                const float3 inertia = (state.rigid - state.previousRigid - gsT_Shift[slot].xyz) * dragPart.z;
                const float3 gravityStep = sim.gravity * (substepSeconds * substepSeconds);
                state.solverPrevious = state.position + inertia;
                state.solverSeconds = substepSeconds;
                state.position += step + gravityStep + inertia;
                guidePoints[base + i] = state;
            }
            AllMemoryBarrierWithGroupSync();
        }
        if (running && t_advance)
        {
            t_workSweeps += 1u + (t_guarded && t_ticks > HAIR_ROD_GUARD_FORECAST_TICKS ? 1u : 0u); // the integration and the forecast
        }

        // 2g. The guard's forecast (S10a): a free point whose move this part differs from its parent's by more than
        //     HAIR_ROD_GUARD_FORECAST of their rest edge takes the part back, halved.
        if ((decide & HAIR_TEAM_ANY_FORECAST) != 0u)
        {
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_FORECAST) == 0u)
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const HairGuidePoint parent = guidePoints[base + i - 1u];
                const HairGuidePoint state = guidePoints[base + i];
                const float3 parentMove = parent.position - simScratch[HairRodScratchSlot(base + i - 1u) + HAIR_ROD_SCRATCH_GUARD].xyz;
                const float3 move = state.position - simScratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD].xyz;
                if (HairRodGuardSplits(move, parentMove, length(state.rigid - parent.rigid)))
                {
                    InterlockedOr(gsT_Split[slot], 1u);
                }
            }
            AllMemoryBarrierWithGroupSync();
        }
        bool stepping = running;
        bool restoring = false;
        if (running && (gsT_Flags[slotMine] & HAIR_TEAM_FORECAST) != 0u && gsT_Split[slotMine] != 0u)
        {
            ++t_workSweeps;
            t_airTakenSteps = t_airTakenSaved;
            t_ticks /= 2u;
            ++t_guardSplits;
            gsT_Flags[slotMine] = (gsT_Flags[slotMine] & ~HAIR_TEAM_RUN) | HAIR_TEAM_RESTORE;
            stepping = false;
            restoring = true;
        }
        decide = HairTeamAny((stepping ? HAIR_TEAM_ANY_STEP : 0u) | (restoring ? HAIR_TEAM_ANY_RESTORE : 0u), groupIndex);

        // The approximate sort (HAIR_TEAM_SORTS): the part's points from 2 binned by expected cost, costly first: within reach of any of their
        // guide's colliders (the collision work's gap and contact tests act there; HairColliderFar), or not. Lanes of a wave then take
        // points of one kind, and a wave of cheap points does not wait on one costly point. Approximate: binned once a part, where the
        // points are after the integration; the passes move them little, and the order changes no result.
        bool sorted = false;
        uint sortedRounds = taskRounds;
        if ((decide & HAIR_TEAM_ANY_STEP) != 0u && advance && HAIR_TEAM_SORTS && gsT_ListCount * gsT_Stride <= HAIR_TEAM_ORDER)
        {
            if (groupIndex == 0u)
            {
                gsT_OrderFront = 0u;
                gsT_OrderBack = 0u;
            }
            AllMemoryBarrierWithGroupSync();
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_RUN) == 0u)
                {
                    continue;
                }
                HairTeamColliderShift(slot);
                const float3 x = guidePoints[gsT_Base[slot] + i].position;
                const float reach = gsT_Fallback[slot].w + HAIR_ROD_CONTACT_BAND;
                bool costly = false;
                for (uint pending = gsT_Mask[slot] | gsT_Unmasked[slot]; pending != 0u && !costly; pending &= pending - 1u)
                {
                    costly = !HairColliderFar(firstbitlow(pending), x, reach);
                }
                uint k;
                if (costly)
                {
                    InterlockedAdd(gsT_OrderFront, 1u, k);
                    gsT_Order[k] = slot | (i << 8u);
                }
                else
                {
                    InterlockedAdd(gsT_OrderBack, 1u, k);
                    gsT_Order[HAIR_TEAM_ORDER - 1u - k] = slot | (i << 8u);
                }
            }
            AllMemoryBarrierWithGroupSync();
            sorted = true;
            sortedRounds = (gsT_OrderFront + gsT_OrderBack + HAIR_TEAM_THREADS - 1u) / HAIR_TEAM_THREADS;
            // (A part whose points are largely near colliders is cooperative whatever its guides: contacts make each guide's sweeps long and
            // the contact work spreads over the lanes; HAIR_TEAM_COSTLY.)
            cooperative = cooperative || (HAIR_TEAM_COSTLY != 0u && gsT_OrderFront * 100u >= HAIR_TEAM_COSTLY * (gsT_OrderFront + gsT_OrderBack));
        }

        // 3, 4r. A part taken back: every point to its kept state. Otherwise, from point 2: the shape pull toward the rigid pose, then
        //        the colliders projected (each push out starts the point's normal reaction).
        if ((decide & HAIR_TEAM_ANY_RESTORE) != 0u)
        {
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTask(t0, groupIndex, false, slot, i) || (gsT_Flags[slot] & HAIR_TEAM_RESTORE) == 0u)
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint keep = HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD;
                HairGuidePoint kept = guidePoints[base + i];
                const float4 a = simScratch[keep];
                const float4 b = simScratch[keep + 1u];
                kept.position = a.xyz;
                kept.solverSeconds = a.w;
                kept.solverPrevious = b.xyz;
                kept.guideBlend = b.w;
                guidePoints[base + i] = kept;
                if (i + 1u < gsT_Count[slot])
                {
                    guideFrames[2u * (base + i)] = simScratch[keep + 2u];
                }
            }
        }
        if ((decide & HAIR_TEAM_ANY_STEP) != 0u && advance)
        {
            for (t0 = 0u; t0 < sortedRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamSortedTask(t0, groupIndex, sorted, slot, i))
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint n = gsT_Count[slot];
                const uint flags = gsT_Flags[slot];
                if ((flags & HAIR_TEAM_RUN) == 0u || !advance || i < 2u)
                {
                    continue;
                }
                if (HairRodBit(gsT_Pins[slot], i))
                {
                    // Step S7: a pin has no contact; its scratch row holds nothing.
                    simScratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_HELD] = float4(0.0f, 0.0f, 0.0f, 0.0f);
                    guidePoints[base + i].guideBlend = 0.0f;
                    continue;
                }
                HairTeamColliderShift(slot);
                const float4 part = gsT_Part[slot];
                const float share = part.x;
                const float margin = gsT_Fallback[slot].w;
                const uint colliderMask = gsT_Mask[slot];
                HairGuidePoint state = guidePoints[base + i];
                float3 position = state.position;
                if (shapeCompliance > 0.0f)
                {
                    const float along = (float)i / (float)(n - 1u);
                    const float compliance = shapeCompliance * along * along / (part.w * part.w);
                    const float3 rootShift = gsT_Shift[slot].xyz;
                    float3 goal = headPosed ? HairRodPosePoint(HairTeamHeadStart(slot), HairTeamHeadEnd(), HairTeamHeadPose(slot), state.previousRigid + rootShift, state.rigid, share)
                                            : lerp(state.previousRigid + rootShift, state.rigid, share);
                    if (goalOutside)
                    {
                        goal = HairRodGoalOutside(goal, colliderMask, share, margin);
                    }
                    position = position + (goal - position) / (1.0f + compliance);
                }
                const float3 integrated = position;
                float reaction = 0.0f;
                uint misses = 0u;
                float closest = 1.0e6f;
                HairBroadCheck(gsT_Unmasked[slot], position, share, margin, misses, closest);
                uint tunnels = 0u;
                for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
                {
                    const uint colliderIndex = firstbitlow(pending);
                    if (!countTunnels && gs_HairColliders[colliderIndex].kind != HAIR_COLLIDER_KIND_FIELD && HairColliderFar(colliderIndex, position, margin))
                    {
                        continue;
                    }
                    const HairColliderMotion motion = HairColliderOf(colliderIndex);
                    if (motion.kind == HAIR_COLLIDER_KIND_FIELD)
                    {
                        float3 entry;
                        float3 entryNormal;
                        if (HairFieldPathCrossed(motion, state.solverPrevious, position, share, margin, entry, entryNormal))
                        {
                            position = entry;
                            tunnels += countTunnels ? 1u : 0u;
                        }
                    }
                    float3 normal;
                    float3 surface;
                    float parameter;
                    const float gap = HairColliderGap(motion, position, share, margin, normal, surface, parameter);
                    if (motion.kind == HAIR_COLLIDER_KIND_CAPSULE && countTunnels)
                    {
                        float3 tunnelA;
                        float3 tunnelB;
                        float3 endA;
                        float3 endB;
                        HairColliderEnds(motion, part.y, tunnelA, tunnelB);
                        HairColliderEnds(motion, share, endA, endB);
                        if (HairTunnelled(state.solverPrevious, integrated, tunnelA, tunnelB, endA, endB, motion.radius))
                        {
                            ++tunnels;
                        }
                    }
                    if (gap < 0.0f)
                    {
                        position = surface;
                        reaction -= gap;
                    }
                }
                if (misses != 0u)
                {
                    InterlockedAdd(gsT_Misses[slot], misses);
                }
                if (closest < 1.0e6f)
                {
                    InterlockedMin(gsT_Closest[slot], HairTeamOrdered(closest));
                }
                if (tunnels != 0u)
                {
                    InterlockedAdd(gsT_Tunnels[slot], tunnels);
                }
                simScratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_HELD] = float4(0.0f, 0.0f, 0.0f, 0.0f);
                state.position = position;
                state.guideBlend = reaction;
                guidePoints[base + i] = state;
            }
            AllMemoryBarrierWithGroupSync();
        }

        // 4r. The frames carried onto their segments (HairRodCarryFrames), then the guide's banded solves on its thread.
        if ((decide & HAIR_TEAM_ANY_STEP) != 0u && advance)
        {
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint k;
                if (!HairTeamTask(t0, groupIndex, false, slot, k) || (gsT_Flags[slot] & HAIR_TEAM_RUN) == 0u || k + 1u >= gsT_Count[slot])
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint rest = gsT_Rest[slot];
                const float3 restAt = guideRest[rest + k].xyz;
                const float3 restNext = guideRest[rest + k + 1u].xyz;
                const float3 at = guidePoints[base + k].position;
                const float3 next = guidePoints[base + k + 1u].position;
                const float3 restDirection = HairSfNormalize(restNext - restAt, gsT_Fallback[slot].xyz);
                HairQuat frame = HairQuatMake(gsT_Root[slot].xyz, gsT_Root[slot].w);
                if (k != 0u)
                {
                    frame = HairRodLoadFrame(guideFrames, base + k, 0u);
                }
                const float3 direction = HairSfNormalizeOrTurned(next - at, frame, restDirection);
                HairRodStoreFrame(guideFrames, base + k, 0u, HairRodTransportFrame(frame, restDirection, direction));
            }
            AllMemoryBarrierWithGroupSync();
            // (Step S13c: a part whose longest guide has HAIR_TEAM_SOLVE_LONG points or more takes the cooperative solve whatever its guides:
            // the serial solve's chain is long there, and its per-point rows and contacts over all the lanes pay; the stretch passes and
            // the frames' update stay on the guide threads, where the cooperative forms measured slower with many guides.)
            if (cooperative || gsT_Stride >= HAIR_TEAM_SOLVE_LONG)
            {
                if (stepping)
                {
                    t_workSweeps += 3u; // the shape pull, the projection and the frames carried
                }
                HairTeamSolve(groupIndex, stepping, t_workSweeps, t_workSolves, t_contactReleases, t_contactResolves, t_contactAdmissions, guidePoints,
                    simScratch, guideFrames, rodRests, guideRest);
            }
            else if (stepping)
            {
                HairTeamColliderShift(slotMine);
                HairRootFollow fallbackFollow = (HairRootFollow)0; // (the solve's diagonal rows keep the rigid poses: only the fallback axis)
                fallbackFollow.basis[2] = gsT_Fallback[slotMine].xyz;
                t_workSweeps += 3u; // the shape pull, the projection and the frames carried
                HairRodReleased released;
                released.a = uint2(0u, 0u);
                released.b = uint2(0u, 0u);
                released.held = uint2(0u, 0u);
                released.slid = uint2(0u, 0u);
                uint substepAdmissions = 0u;
                uint overshoots = t_frictionOvershoots;
                float3 clampReaction = t_clampReaction;
                for (uint solve = 0u; solve < HAIR_ROD_CONTACT_SOLVES; ++solve)
                {
                    const uint releases = HairRodSolve(guidePoints, simScratch, guideFrames, rodRests, guideRest, t_restBase, t_base, t_restBase, t_pointCount,
                        fallbackFollow, fallbackFollow, HairTeamSolveParameters(slotMine), gsT_Mask[slotMine], frameShare, simTrace, HAIR_INVALID_INDEX, released,
                        solve + 1u == HAIR_ROD_CONTACT_SOLVES, substepAdmissions, overshoots, gsT_Pins[slotMine], HAIR_INVALID_INDEX, 0u, clampReaction, true);
                    ++t_workSolves;
                    t_workSweeps += 2u;
                    if (releases == 0u)
                    {
                        break;
                    }
                    t_contactReleases += releases;
                    ++t_contactResolves;
                    HairRodUndoSolve(guidePoints, simScratch, t_base, t_pointCount, released, false);
                    ++t_workSweeps;
                }
                t_frictionOvershoots = overshoots;
                t_clampReaction = clampReaction;
                t_contactAdmissions += substepAdmissions;
            }
        }

        // 5, 6. Collide and solve stretch, three times (and the guard's extra passes), then collide once more.
        uint lastPass = HAIR_STRETCH_PASSES;
        float guardWorst = 0.0f;
        bool inPasses = stepping;
        if (stepping)
        {
            gsT_LastPass[slotMine] = lastPass;
            gsT_Flags[slotMine] |= HAIR_TEAM_PASS;
        }
        for (uint pass = 0u;; ++pass)
        {
            if (HairTeamAny(inPasses ? 1u : 0u, groupIndex) == 0u)
            {
                break;
            }
            for (t0 = 0u; t0 < sortedRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamSortedTask(t0, groupIndex, sorted, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_PASS) == 0u || HairRodBit(gsT_Pins[slot], i))
                {
                    continue; // (step S7: pins are not collided)
                }
                const uint colliderMask = gsT_Mask[slot];
                const uint unmasked = gsT_Unmasked[slot];
                if ((colliderMask | unmasked) == 0u)
                {
                    continue;
                }
                HairTeamColliderShift(slot);
                const uint base = gsT_Base[slot];
                const float4 part = gsT_Part[slot];
                const float share = part.x;
                const float margin = gsT_Fallback[slot].w;
                const uint guideLast = gsT_LastPass[slot];
                HairGuidePoint state = guidePoints[base + i];
                bool moved = false;
                float3 contactNormal = float3(0.0f, 0.0f, 0.0f);
                uint contactCollider = 0u;
                uint misses = 0u;
                float closest = 1.0e6f;
                HairBroadCheck(unmasked, state.position, share, margin, misses, closest);
                float penetration = 0.0f;
                for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
                {
                    const uint colliderIndex = firstbitlow(pending);
                    if (HairColliderFar(colliderIndex, state.position, margin + HAIR_ROD_CONTACT_BAND))
                    {
                        continue;
                    }
                    const HairColliderMotion motion = HairColliderOf(colliderIndex);
                    float3 normal;
                    float3 surface;
                    float parameter;
                    const float gap = HairColliderGap(motion, state.position, share, margin, normal, surface, parameter);
                    if (gap <= HAIR_ROD_CONTACT_BAND && dot(contactNormal, contactNormal) == 0.0f)
                    {
                        contactNormal = normal;
                        contactCollider = colliderIndex;
                    }
                    if (gap >= 0.0f)
                    {
                        continue;
                    }
                    state.position = surface;
                    moved = true;
                    state.guideBlend -= gap;
                    if (pass == 0u)
                    {
                        penetration = max(penetration, -gap);
                    }
                }
                if (advance && dot(contactNormal, contactNormal) > 0.0f && (pass == 0u || pass == guideLast))
                {
                    const HairColliderMotion contactMotion = HairColliderOf(contactCollider);
                    const float3 surfaceStep = HairColliderSurfaceStep(contactMotion, state.position, part.y, share, part.z) +
                        HairColliderDeformStep(contactMotion, state.position, share, part.z);
                    const float3 relative = state.position - state.solverPrevious - surfaceStep;
                    if (pass == 0u && state.guideBlend > 0.0f)
                    {
                        state.position += HairRodFrictionMove(relative, contactNormal, state.guideBlend, gsT_Material[slot].x, gsT_Material[slot].y);
                    }
                    if (pass == guideLast)
                    {
                        state.solverPrevious += contactNormal * min(dot(relative, contactNormal), 0.0f);
                    }
                    moved = true;
                }
                if (moved)
                {
                    guidePoints[base + i] = state;
                    if (stretchSkip)
                    {
                        InterlockedOr(gsT_Flags[slot], HAIR_TEAM_COLLIDED);
                    }
                }
                if (misses != 0u)
                {
                    InterlockedAdd(gsT_Misses[slot], misses);
                }
                if (closest < 1.0e6f)
                {
                    InterlockedMin(gsT_Closest[slot], HairTeamOrdered(closest));
                }
                if (penetration > 0.0f)
                {
                    InterlockedMax(gsT_Penetration[slot], asuint(penetration));
                }
            }
            AllMemoryBarrierWithGroupSync();
            bool stretching = false;
            if (inPasses)
            {
                ++t_workSweeps; // the collision
                if (pass == lastPass)
                {
                    gsT_Flags[slotMine] &= ~HAIR_TEAM_PASS;
                    inPasses = false;
                }
                else
                {
                    ++t_workPasses;
                    t_workSweeps += 2u; // the stretch pass's elimination and back substitution
                    stretching = true;
                    gsT_Flags[slotMine] = (gsT_Flags[slotMine] & ~(HAIR_TEAM_BOUND | HAIR_TEAM_MEASURE | HAIR_TEAM_TRIAL)) | HAIR_TEAM_STRETCH;
                    gsT_Strain[slotMine] = 0u;
                    gsT_Material[slotMine].z = t_stretchCompliance;
                }
            }
            // (Step S13b: with team_parallel's in-wave passes every part takes them, whatever its guides.)
            if (!cooperative && !(HAIR_TEAM_PARALLEL_STRETCH && HairTeamWaveFits()))
            {
                if (stretching)
                {
                    // Step S16b (rod_stretch_skip): a pass after the first is left out while the last left the guide's strain at rounding level
                    // and no collision pass has moved it since.
                    const bool skipPass = stretchSkip && pass != 0u && t_passStrainAfter <= HAIR_ROD_STRETCH_SKIP &&
                        (gsT_Flags[slotMine] & HAIR_TEAM_COLLIDED) == 0u;
                    gsT_Flags[slotMine] &= ~HAIR_TEAM_COLLIDED;
                    if (skipPass)
                    {
                        --t_workPasses;
                        t_workSweeps -= 2u;
                    }
                    else
                    {
                        HairTeamStretchPass(guidePoints, simScratch, pass, slotMine);
                    }
                    if (t_guarded && !t_guardFutile && pass + 1u >= HAIR_STRETCH_PASSES)
                    {
                        const float next = HairRodGuardStrain(guidePoints, t_base, t_pointCount, gsT_Pins[slotMine]);
                        ++t_workSweeps;
                        const bool progress = pass + 1u == HAIR_STRETCH_PASSES || next < guardWorst * HAIR_ROD_GUARD_PROGRESS;
                        guardWorst = next;
                        if (progress && next > HAIR_ROD_GUARD_TOLERANCE && pass + 1u < HAIR_STRETCH_PASSES + HAIR_ROD_GUARD_EXTRA_PASSES)
                        {
                            lastPass = pass + 2u;
                            ++t_guardExtraPasses;
                        }
                    }
                    gsT_Flags[slotMine] &= ~HAIR_TEAM_STRETCH;
                    gsT_LastPass[slotMine] = lastPass;
                }
                continue;
            }
            if (HairTeamAny(stretching ? 1u : 0u, groupIndex) == 0u)
            {
                continue;
            }

            // Step S13b (hair.sim team_parallel bit 1): when a guide fits a wave, the pass is one round a wave of guides and no recurrence on the
            // guide's thread: each lane one constraint's terms (as below), the tridiagonal solved across the guide's lanes (HairTeamCyclicSolve),
            // its upper point's move from its multiplier and the next lane's; the guide's largest strain before the pass from its lanes
            // (HairTeamWaveMax) decides the bound, as on the guide's thread.
            const bool stretchInWave = HAIR_TEAM_PARALLEL_STRETCH && HairTeamWaveFits();
            uint bound = 0u;
            if (stretchInWave)
            {
                const uint steps = HairTeamWaveSteps();
                const uint rounds = HairTeamWaveRounds();
                const uint wave = groupIndex / HAIR_TEAM_WAVE;
                const uint lane = groupIndex % HAIR_TEAM_WAVE;
                for (uint round = 0u; round < rounds; ++round)
                {
                    uint slot;
                    uint j;
                    uint first;
                    const bool listed = HairTeamWaveTask(round, wave, lane, slot, j, first);
                    const uint n = listed ? gsT_Count[slot] : 0u;
                    const bool active = listed && (gsT_Flags[slot] & HAIR_TEAM_STRETCH) != 0u && j + 3u <= n; // constraint j + 1 <= n - 2
                    const uint constraint = j + 1u;
                    const uint base = gsT_Base[slot];
                    const uint2 pins = gsT_Pins[slot];
                    float a = 0.0f;
                    float b = 1.0f;
                    float c = 0.0f;
                    float d = 0.0f;
                    float strain = 0.0f;
                    float3 normal = float3(0.0f, 0.0f, 0.0f);
                    float3 normalAfter = normal;
                    if (active)
                    {
                        const float3 fallback = gsT_Fallback[slot].xyz;
                        const HairGuidePoint lower = guidePoints[base + constraint];
                        const HairGuidePoint upper = guidePoints[base + constraint + 1u];
                        const float3 delta = upper.position - lower.position;
                        const float3 restDelta = upper.rigid - lower.rigid;
                        const bool lowerPinned = constraint == 1u || HairRodBit(pins, constraint);
                        const bool upperPinned = HairRodBit(pins, constraint + 1u);
                        if (!(lowerPinned && upperPinned))
                        {
                            strain = HairRodSegmentStrain(lower.position, upper.position, length(restDelta));
                            InterlockedMax(gsT_Strain[slot], asuint(strain));
                        }
                        normal = HairSafeNormalizeOrRest(delta, restDelta, fallback);
                        float3 normalBefore = float3(0.0f, 0.0f, 0.0f);
                        if (constraint >= 2u)
                        {
                            const HairGuidePoint below = guidePoints[base + constraint - 1u];
                            normalBefore = HairSafeNormalizeOrRest(lower.position - below.position, lower.rigid - below.rigid, fallback);
                        }
                        if (constraint + 2u < n)
                        {
                            const HairGuidePoint above = guidePoints[base + constraint + 2u];
                            normalAfter = HairSafeNormalizeOrRest(above.position - upper.position, above.rigid - upper.rigid, fallback);
                        }
                        const float lowerWeight = lowerPinned ? 0.0f : HairRodSolveWeight(simScratch, base + constraint);
                        const float upperWeight = upperPinned ? 0.0f : HairRodSolveWeight(simScratch, base + constraint + 1u);
                        a = -lowerWeight * dot(normalBefore, normal);
                        b = lowerPinned && upperPinned ? (constraint == 1u ? 1.0f : 2.0f) : lowerWeight + upperWeight + gsT_Material[slot].z;
                        c = -upperWeight * dot(normal, normalAfter);
                        d = length(restDelta) - length(delta);
                    }
                    const float multiplier = HairTeamCyclicSolve(a, b, c, d, lane, steps);
                    const float multiplierAfter = WaveReadLaneAt(multiplier, min(lane + 1u, HAIR_TEAM_WAVE - 1u));
                    const float strainBefore = HairTeamWaveMax(strain, lane, j, first, steps);
                    if (!active)
                    {
                        continue;
                    }
                    // (The last constraint's normal after is zero: its point has no constraint above.)
                    const uint i = constraint + 1u;
                    const float3 move = normal * multiplier - normalAfter * multiplierAfter;
                    if (strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE) // the bounded path (friction through the solve: HairSimulateRodCS)
                    {
                        const float upperWeight = HairRodBit(pins, i) ? 0.0f : HairRodSolveWeight(simScratch, base + i);
                        simScratch[HairRodScratchSlot(base + i)] = float4(move * upperWeight, 0.0f);
                        if (j == 0u)
                        {
                            InterlockedOr(gsT_Flags[slot], HAIR_TEAM_BOUND);
                        }
                        bound = 1u;
                    }
                    else if ((pins.x | pins.y) != 0u)
                    {
                        guidePoints[base + i].position += move * (HairRodBit(pins, i) ? 0.0f : 1.0f);
                    }
                    else
                    {
                        guidePoints[base + i].position += move;
                    }
                }
            }

            // Stretch (HairSimulate's step 5; one pass): each constraint c = point - 1 worked out at its upper point (its normal, the
            // normals beside it, its row's terms, its strain before the pass: HairSimulate's forward loop has the arithmetic), the
            // tridiagonal recurrences on the guide's thread, then each point's move. A pass that starts above the bound's threshold
            // keeps the moves (first scratch row) and tries shares of them (HairTeamMeasure).
            for (t0 = 0u; t0 < (stretchInWave ? 0u : taskRounds); ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_STRETCH) == 0u)
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint n = gsT_Count[slot];
                const uint2 pins = gsT_Pins[slot];
                const float3 fallback = gsT_Fallback[slot].xyz;
                const uint constraint = i - 1u;
                const HairGuidePoint lower = guidePoints[base + constraint];
                const HairGuidePoint upper = guidePoints[base + constraint + 1u];
                const float3 delta = upper.position - lower.position;
                const float3 restDelta = upper.rigid - lower.rigid;
                const bool lowerPinned = constraint == 1u || HairRodBit(pins, constraint);
                const bool upperPinned = HairRodBit(pins, constraint + 1u);
                if (!(lowerPinned && upperPinned))
                {
                    InterlockedMax(gsT_Strain[slot], asuint(HairRodSegmentStrain(lower.position, upper.position, length(restDelta))));
                }
                const float3 normal = HairSafeNormalizeOrRest(delta, restDelta, fallback);
                float3 normalBefore = float3(0.0f, 0.0f, 0.0f);
                if (constraint >= 2u)
                {
                    const HairGuidePoint below = guidePoints[base + constraint - 1u];
                    normalBefore = HairSafeNormalizeOrRest(lower.position - below.position, lower.rigid - below.rigid, fallback);
                }
                float3 normalAfter = float3(0.0f, 0.0f, 0.0f);
                if (constraint + 2u < n)
                {
                    const HairGuidePoint above = guidePoints[base + constraint + 2u];
                    normalAfter = HairSafeNormalizeOrRest(above.position - upper.position, above.rigid - upper.rigid, fallback);
                }
                const float lowerWeight = lowerPinned ? 0.0f : HairRodSolveWeight(simScratch, base + constraint);
                const float upperWeight = upperPinned ? 0.0f : HairRodSolveWeight(simScratch, base + constraint + 1u);
                const float offDiagonal = -lowerWeight * dot(normalBefore, normal);
                const uint row = HairRodScratchSlot(base + i);
                simScratch[row + 3u] = float4(offDiagonal, lowerWeight + upperWeight + gsT_Material[slot].z, length(restDelta) - length(delta), dot(normal, normalAfter));
                simScratch[row + 4u] = float4(0.0f, normal);
            }
            if (!stretchInWave)
            {
                AllMemoryBarrierWithGroupSync();
            }
            if (stretching && !stretchInWave)
            {
                // The forward elimination and the multipliers from the tip (HairSimulate's loops, on the terms above).
                const uint base = t_base;
                const uint pointCount = t_pointCount;
                const uint2 pins = gsT_Pins[slotMine];
                float pivotBefore = 1.0f;
                float solvedBefore = 0.0f;
                uint constraint;
                uint j;
                for (uint first = 1u; first + 1u < pointCount; first += HAIR_TEAM_BATCH)
                {
                    float4 batch[HAIR_TEAM_BATCH]; // (step S13a: a batch's terms read together, HAIR_TEAM_BATCH)
                    [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
                    {
                        batch[j] = simScratch[HairRodScratchSlot(base + min(first + j + 1u, pointCount - 1u)) + 3u];
                    }
                    [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
                    {
                        constraint = first + j;
                        if (constraint + 1u < pointCount)
                        {
                            const float4 terms = batch[j];
                            const bool lowerFree = !(constraint == 1u || HairRodBit(pins, constraint));
                            const bool upperFree = !HairRodBit(pins, constraint + 1u);
                            float pivot = terms.y - terms.x * terms.x / pivotBefore;
                            if (!lowerFree && !upperFree)
                            {
                                pivot = constraint == 1u ? 1.0f : 2.0f;
                            }
                            const float solved = (terms.z - terms.x * solvedBefore) / pivot;
                            guidePoints[base + constraint + 1u].scratch0 = pivot;
                            guidePoints[base + constraint + 1u].scratch1 = solved;
                            pivotBefore = pivot;
                            solvedBefore = solved;
                        }
                    }
                }
                const float strainBefore = asfloat(gsT_Strain[slotMine]);
                const bool boundedPass = strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE; // (friction through the solve: HairSimulateRodCS)
                float multiplierAfter = 0.0f;
                for (uint top = pointCount - 2u; top >= 1u; top = top > HAIR_TEAM_BATCH ? top - HAIR_TEAM_BATCH : 0u)
                {
                    float3 batch[HAIR_TEAM_BATCH]; // pivot, solved, coupling to the constraint after
                    [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
                    {
                        const uint at = base + (top > j ? top - j : 1u) + 1u;
                        batch[j] = float3(guidePoints[at].scratch0, guidePoints[at].scratch1, simScratch[HairRodScratchSlot(at) + 3u].w);
                    }
                    [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
                    {
                        constraint = top - j;
                        if (top > j)
                        {
                            const uint row = HairRodScratchSlot(base + constraint + 1u);
                            const float upperWeight = HairRodBit(pins, constraint + 1u) ? 0.0f : 1.0f;
                            const float multiplier = batch[j].y + upperWeight * batch[j].z * multiplierAfter / batch[j].x;
                            simScratch[row + 4u].x = multiplier;
                            multiplierAfter = multiplier;
                        }
                    }
                }
                if (boundedPass)
                {
                    ++t_workSweeps; // the moves applied
                    gsT_Flags[slotMine] |= HAIR_TEAM_BOUND;
                    bound = 1u;
                }
            }
            bound = HairTeamAny(bound, groupIndex);
            if (stretchInWave && stretching && (gsT_Flags[slotMine] & HAIR_TEAM_BOUND) != 0u)
            {
                ++t_workSweeps; // the moves applied
            }
            // Each point's move: the direct path, or kept for the bound.
            for (t0 = 0u; t0 < (stretchInWave ? 0u : taskRounds); ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_STRETCH) == 0u)
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint n = gsT_Count[slot];
                const uint2 pins = gsT_Pins[slot];
                const float4 own = simScratch[HairRodScratchSlot(base + i) + 4u];
                const float4 after = i + 1u < n ? simScratch[HairRodScratchSlot(base + i + 1u) + 4u] : float4(0.0f, 0.0f, 0.0f, 0.0f);
                const bool pinnedGuide = (pins.x | pins.y) != 0u;
                if ((gsT_Flags[slot] & HAIR_TEAM_BOUND) != 0u)
                {
                    const float upperWeight = HairRodBit(pins, i) ? 0.0f : HairRodSolveWeight(simScratch, base + i);
                    simScratch[HairRodScratchSlot(base + i)] = float4((own.yzw * own.x - after.yzw * after.x) * upperWeight, 0.0f);
                }
                else if (pinnedGuide)
                {
                    const float upperWeight = HairRodBit(pins, i) ? 0.0f : 1.0f;
                    guidePoints[base + i].position += (own.yzw * own.x - after.yzw * after.x) * upperWeight;
                }
                else
                {
                    guidePoints[base + i].position += own.yzw * own.x - after.yzw * after.x;
                }
            }
            if (bound != 0u)
            {
                // Step S4d's bound: the largest strain with `trial` of the moves taken, from all of them by halves; the first share that does not
                // raise it, or none (HairSimulate's loop, its measure spread over the threads).
                float share = 1.0f;
                float trial = 1.0f;
                bool raised = false;
                uint attempt = 0u;
                bool trying = stretching && (gsT_Flags[slotMine] & HAIR_TEAM_BOUND) != 0u;
                const float strainBefore = trying ? asfloat(gsT_Strain[slotMine]) : 0.0f;
                for (;;)
                {
                    if (trying)
                    {
                        gsT_Flags[slotMine] |= HAIR_TEAM_MEASURE | HAIR_TEAM_TRIAL;
                        gsT_Trial[slotMine] = trial;
                        gsT_Strain[slotMine] = 0u;
                        ++t_workBound;
                    }
                    else if (groupIndex < HAIR_TEAM_GUIDES)
                    {
                        gsT_Flags[slotMine] &= ~(HAIR_TEAM_MEASURE | HAIR_TEAM_TRIAL);
                    }
                    if (HairTeamAny(trying ? 1u : 0u, groupIndex) == 0u)
                    {
                        break;
                    }
                    HairTeamMeasure(taskRounds, groupIndex, guidePoints, simScratch);
                    if (trying)
                    {
                        const float strainAfter = asfloat(gsT_Strain[slotMine]);
                        if (attempt == 0u)
                        {
                            raised = strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE && strainAfter > strainBefore;
                            if (!raised)
                            {
                                trying = false;
                            }
                            share = 0.0f;
                        }
                        else if (strainAfter <= strainBefore)
                        {
                            share = trial;
                            trying = false;
                        }
                        trial *= 0.5f;
                        ++attempt;
                        trying = trying && attempt <= HAIR_ROD_STRETCH_BOUND_HALVINGS;
                    }
                }
                if (stretching && (gsT_Flags[slotMine] & HAIR_TEAM_BOUND) != 0u)
                {
                    share = raised ? share : 1.0f;
                    if (raised)
                    {
                        ++t_stretchRaised;
                        if (share > 0.0f)
                        {
                            ++t_stretchShortened;
                        }
                        else
                        {
                            ++t_stretchDiscarded;
                        }
                    }
                    gsT_Trial[slotMine] = share;
                    gsT_Flags[slotMine] &= ~(HAIR_TEAM_MEASURE | HAIR_TEAM_TRIAL);
                }
                AllMemoryBarrierWithGroupSync();
                for (t0 = 0u; t0 < taskRounds; ++t0)
                {
                    uint slot;
                    uint i;
                    if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_BOUND) == 0u)
                    {
                        continue;
                    }
                    const uint base = gsT_Base[slot];
                    guidePoints[base + i].position += simScratch[HairRodScratchSlot(base + i)].xyz * gsT_Trial[slot];
                }
            }
            // Step S10a: after the usual passes, another while the largest |strain| is above the tolerance and improving.
            const bool extra = stretching && t_guarded && !t_guardFutile && pass + 1u >= HAIR_STRETCH_PASSES;
            if (stretching)
            {
                gsT_Flags[slotMine] = (gsT_Flags[slotMine] & ~(HAIR_TEAM_STRETCH | HAIR_TEAM_BOUND | HAIR_TEAM_TRIAL | HAIR_TEAM_MEASURE)) |
                    (extra ? HAIR_TEAM_MEASURE : 0u);
                gsT_Strain[slotMine] = 0u;
            }
            if (HairTeamAny(extra ? 1u : 0u, groupIndex) != 0u)
            {
                HairTeamMeasure(taskRounds, groupIndex, guidePoints, simScratch);
            }
            if (extra)
            {
                const float next = asfloat(gsT_Strain[slotMine]);
                ++t_workSweeps;
                const bool progress = pass + 1u == HAIR_STRETCH_PASSES || next < guardWorst * HAIR_ROD_GUARD_PROGRESS;
                guardWorst = next;
                if (progress && next > HAIR_ROD_GUARD_TOLERANCE && pass + 1u < HAIR_STRETCH_PASSES + HAIR_ROD_GUARD_EXTRA_PASSES)
                {
                    lastPass = pass + 2u;
                    ++t_guardExtraPasses;
                }
                gsT_Flags[slotMine] &= ~HAIR_TEAM_MEASURE;
            }
            if (stretching)
            {
                gsT_LastPass[slotMine] = lastPass;
            }
        }

        // The part's end: the substep-end strain (by the threads), then on the guide's thread the guard's retry, the frames' update, the next
        // part.
        if (stepping)
        {
            gsT_Flags[slotMine] = (gsT_Flags[slotMine] & ~(HAIR_TEAM_TRIAL | HAIR_TEAM_BOUND | HAIR_TEAM_STRETCH)) | HAIR_TEAM_MEASURE;
            gsT_Strain[slotMine] = 0u;
        }
        if (HairTeamAny(stepping ? 1u : 0u, groupIndex) != 0u)
        {
            HairTeamMeasure(taskRounds, groupIndex, guidePoints, simScratch);
        }
        bool framing = false;
        if (stepping)
        {
            gsT_Flags[slotMine] &= ~HAIR_TEAM_MEASURE;
            HairTeamColliderShift(slotMine);
            bool retry = false;
            const float endStrain = asfloat(gsT_Strain[slotMine]);
            ++t_workSweeps;
            if (t_guarded && endStrain > HAIR_ROD_GUARD_TOLERANCE)
            {
                if (!t_guardFutile)
                {
                    const float partTravel = t_colliderTravel * ((float)t_ticks / (float)t_tickTotal);
                    t_guardFutile = HairRodGuardStartedInside(simScratch, t_base, gsT_Mask[slotMine], frameShare, HAIR_ROD_GUARD_INSIDE + partTravel);
                    if (!t_guardFutile && HairRodGuardStartedSqueezed(simScratch, t_base, t_pointCount, gsT_Pins[slotMine], gsT_Mask[slotMine], frameShare,
                            gsT_Fallback[slotMine].w, HAIR_ROD_GUARD_SQUEEZE_BAND + partTravel))
                    {
                        t_guardFutile = true;
                        t_guardSqueezed = true;
                    }
                }
                if (t_ticks > 1u && HairRodGuardMayHalve(t_guardSplits + t_guardRetries, t_guardFutile, t_askedSubsteps))
                {
                    HairRodGuardRestore(guidePoints, guideFrames, simScratch, t_base, t_pointCount);
                    ++t_workSweeps;
                    t_slide = t_slideSaved;
                    t_airTakenSteps = t_airTakenSaved;
                    t_ticks /= 2u;
                    ++t_guardRetries;
                    retry = true;
                }
                else
                {
                    ++t_guardCapped;
                }
            }
            if (!retry)
            {
                t_substepStrainMax = max(t_substepStrainMax, endStrain);
                framing = true;
            }
        }

        // 7r. The frames: exact Newton steps with a line search until no frame turns by more than HAIR_ROD_TWIST_TOLERANCE, at most
        //     HAIR_ROD_TWIST_ITERATIONS (HairTeamFramesStep).
        const bool framed = framing;
        float turned = 1.0f;
        uint energy = t_workEnergy;
        // (Step S13b: with team_parallel's in-wave frames step every part takes it, whatever its guides.)
        const bool framesInWave = HAIR_TEAM_PARALLEL_FRAMES && HairTeamWaveFits();
        if (!cooperative && !framesInWave && framing)
        {
            for (uint iteration = 0u; iteration < HAIR_ROD_TWIST_ITERATIONS; ++iteration)
            {
                turned = HairRodUpdateFrames(guidePoints, guideFrames, rodRests, guideRest, t_restBase, t_base, t_restBase, t_pointCount, substepRoot,
                    HairTeamSolveParameters(slotMine), gsT_Fallback[slotMine].xyz, true, gsT_Pins[slotMine], energy);
                ++t_twistIterations;
                t_workSweeps += 2u;
                if (turned <= (framesSettle ? HAIR_ROD_TWIST_SETTLE : HAIR_ROD_TWIST_TOLERANCE))
                {
                    break;
                }
            }
            framing = false;
        }
        for (uint iteration = 0u; cooperative || framesInWave; ++iteration)
        {
            if (groupIndex < HAIR_TEAM_GUIDES)
            {
                gsT_Flags[slotMine] = framing ? gsT_Flags[slotMine] | HAIR_TEAM_FRAMES : gsT_Flags[slotMine] & ~(HAIR_TEAM_FRAMES | HAIR_TEAM_SEARCH);
                gsT_Trial[slotMine] = 1.0f;
            }
            if (HairTeamAny(framing ? 1u : 0u, groupIndex) == 0u)
            {
                break;
            }
            const float step = HairTeamFramesStep(taskRounds, groupIndex, framing, energy, guidePoints, guideFrames, simScratch, rodRests, guideRest);
            if (framing)
            {
                turned = step;
                ++t_twistIterations;
                t_workSweeps += 2u;
                framing = turned > (framesSettle ? HAIR_ROD_TWIST_SETTLE : HAIR_ROD_TWIST_TOLERANCE) && iteration + 1u < HAIR_ROD_TWIST_ITERATIONS;
            }
        }
        if (framed)
        {
            t_workEnergy = energy;
            t_twistResidual = max(t_twistResidual, turned);
            if (t_guarded)
            {
                t_tick = tickEnd;
                t_ticks = HairRodGuardNextTicks(t_tick);
                ++t_guardSubsteps;
            }
        }
        if (running)
        {
            ++t_substep;
        }
        AllMemoryBarrierWithGroupSync();
    }

    if (live)
    {
        HairTeamEnd(groupId, groupIndex);
    }
}

#endif // HAIR_SIMULATE_TEAM_HLSLI
