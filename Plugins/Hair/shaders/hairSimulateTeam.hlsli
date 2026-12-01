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
// guide's thread (HairTeamSolve, the stretch block, HairTeamFramesStep). Guides whose part count differs simply leave the list. The arithmetic of every point is HairSimulate's; only the order across points changes where
// that order does not matter. What the kernel does not cover is left to HairSimulateRodCS by the CPU (HairRuntime.cpp: traces,
// rigs, rod_stick, rod_friction_solve, rod_segment_contact, the physical drag, guide contacts).

#ifndef HAIR_TEAM_THREADS
#define HAIR_TEAM_THREADS 128u
#endif
#define HAIR_TEAM_GUIDES 64u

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
// The solve's chunks: a guide's points from 2 in runs of at most one wave's lanes, each run in one wave, so that a point's rows and
// contact reach its neighbours by WaveReadLaneAt. HAIR_TEAM_WAVE lanes a wave (32: the solve's chunks need it).
#define HAIR_TEAM_WAVE 32u
#define HAIR_TEAM_WAVES (HAIR_TEAM_THREADS / HAIR_TEAM_WAVE)
#define HAIR_TEAM_CHUNKS (3u * HAIR_TEAM_GUIDES)
// The group's decisions (HairTeamAny).
#define HAIR_TEAM_ANY_FORECAST 1u
#define HAIR_TEAM_ANY_STEP 2u
#define HAIR_TEAM_ANY_RESTORE 4u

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
groupshared float4 gsT_Rod;
// The solve: each guide's released contact normals (HairRodReleased::a and b, two uints each), and what its points' decisions count.
groupshared uint gsT_ReleasedA0[HAIR_TEAM_GUIDES];
groupshared uint gsT_ReleasedA1[HAIR_TEAM_GUIDES];
groupshared uint gsT_ReleasedB0[HAIR_TEAM_GUIDES];
groupshared uint gsT_ReleasedB1[HAIR_TEAM_GUIDES];
groupshared uint gsT_Releases[HAIR_TEAM_GUIDES];
groupshared uint gsT_Admissions[HAIR_TEAM_GUIDES];
groupshared uint gsT_Chunk[HAIR_TEAM_CHUNKS]; // a guide's slot (low 8 bits) and its chunk's index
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

// Task t of the part's list: the guide's slot and its point; `descending`: a guide's points from its tip (a task's parent is
// then in the same round of HAIR_TEAM_THREADS tasks or a later one).
bool HairTeamTask(uint round, uint groupIndex, bool descending, out uint slot, out uint i)
{
    const uint stride = gsT_Stride;
    const uint t = round * HAIR_TEAM_THREADS + groupIndex;
    const uint k = t / max(stride, 1u);
    const uint j = t - k * stride;
    slot = k < gsT_ListCount ? gsT_List[k] : 0u;
    i = descending ? stride - 1u - j : j;
    return k < gsT_ListCount && i < gsT_Count[slot];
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

// The guide's state between its frame's start and end: hairSimulateBegin.hlsli's names, kept by its thread.
static uint t_instanceIndex;
static uint t_rank;
static uint t_pointCount;
static uint t_base;
static bool t_keepsFrames;
static bool t_keepShape;
static uint t_guideState;
static float t_guideBlend;
static uint t_restBase;
static uint t_restRow;
static bool t_tracing;
static uint t_traceCursor;
static uint t_traceCapacity;
// (No struct-typed statics: DXC folded some whole-struct static copies to their zero start values (the frame's HairSimFrameGPU, the
// head poses). Every guide value the substeps keep is a scalar or a vector; HairTeamFollow, HairTeamRig and HairTeamParameters
// rebuild the structs.)
static float3 t_followRestPosition;
static float3 t_followRestBasis0;
static float3 t_followRestBasis1;
static float3 t_followRestBasis2;
static float3 t_followPosition;
static float3 t_followBasis0;
static float3 t_followBasis1;
static float3 t_followBasis2;
static float t_followScale;
static float3 t_previousPosition;
static float3 t_previousBasis0;
static float3 t_previousBasis1;
static float3 t_previousBasis2;
static float t_previousScale;
static uint2 t_pins;
static bool t_reset;
static bool t_promoted;
static uint t_gridPoints;
static float t_gridPicSum;
static float t_gridPressureSum;
static uint t_fieldPoints;
static float t_fieldRelativeMax;
static uint t_airPoints;
static float t_airSum;
static float t_airSquares;
static uint t_leewardPoints;
static float t_leewardSum;
static uint t_innerPoints;
static float t_innerForce;
static float t_outerForce;
static float t_airTaken;
static bool t_porousAir;
static float t_airTakenSteps;
static float3 t_rootShift;
static float3 t_rootMove;
static bool t_advance;
static uint t_solidColliders;
static uint2 t_coverPins;
static uint t_colliderMask;
static uint t_unmaskedColliders;
static float t_colliderTravel;
static bool t_wasAsleep;
static bool t_asleep;
static bool t_broadCheck;
static uint t_broadMisses;
static float t_broadClosest;
static uint2 t_covered;
static float4 t_rootRotation;
static float4 t_previousRootRotation;
static uint t_askedSubsteps;
static uint t_substepCount;
static float t_slide;
static float3 t_clampReaction;
static float t_tieWorst;
static float t_substepSeconds;
static float t_drag;
static float t_dragShare;
static float t_alongDragShare;
static float3 t_gravityStep;
static float t_stretchCompliance;
static float t_carried;
static float t_rodBendCompliance;
static float t_rodTwistRatio;
static float t_rodInverseStepSquared;
static float t_rodSubstepSeconds;
static float t_rodForceScale;
static float t_rodScale;
static float t_rodMargin;
static float t_rodStaticFriction;
static float t_rodKineticFriction;
static float t_rodFrictionSolve;
static float t_rodMaterialLength;
static float t_staticFriction;
static float t_kineticFriction;
static float t_collisionMargin;
static bool t_frictionSolve;
static uint t_frictionSlides;
static uint t_stretchReleases;
static uint t_frictionOvershoots;
static uint t_clampedPoints;
static bool t_countTunnels;
static uint t_segmentContacts;
static uint t_tunnels;
static uint t_contactReleases;
static uint t_contactResolves;
static uint t_contactAdmissions;
static float t_solvePenetration;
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
static bool t_headPosed;

HairRootFollow HairTeamFollow(bool previous)
{
    HairRootFollow follow;
    follow.restPosition = t_followRestPosition;
    follow.restBasis = float3x3(t_followRestBasis0, t_followRestBasis1, t_followRestBasis2);
    follow.position = previous ? t_previousPosition : t_followPosition;
    follow.basis = previous ? float3x3(t_previousBasis0, t_previousBasis1, t_previousBasis2) : float3x3(t_followBasis0, t_followBasis1, t_followBasis2);
    follow.scale = previous ? t_previousScale : t_followScale;
    return follow;
}

// The guide's rig: the team kernel takes no instance with ties (HairRuntime.cpp), so only its pins (covered points, a cover's).
HairRigGuide HairTeamRig()
{
    HairRigGuide rig = (HairRigGuide)0;
    rig.tie = HAIR_INVALID_INDEX;
    rig.tiePoint = HAIR_INVALID_INDEX;
    rig.clampFirst = HAIR_INVALID_INDEX;
    rig.pins = t_pins;
    return rig;
}

HairRodParameters HairTeamParameters()
{
    HairRodParameters p;
    p.bendCompliance = t_rodBendCompliance;
    p.twistRatio = t_rodTwistRatio;
    p.inverseStepSquared = t_rodInverseStepSquared;
    p.substepSeconds = t_rodSubstepSeconds;
    p.forceScale = t_rodForceScale;
    p.scale = t_rodScale;
    p.margin = t_rodMargin;
    p.staticFriction = t_rodStaticFriction;
    p.kineticFriction = t_rodKineticFriction;
    p.frictionSolve = t_rodFrictionSolve;
    p.materialLength = t_rodMaterialLength;
    return p;
}

// The guide's frame up to its substeps (thread k < 64 for guide k; the others leave at once). False: no substeps here, nothing
// at its end either (HairSimulate's thread returns there).
bool HairTeamBegin(uint3 groupId, uint groupIndex)
{
    const uint solver = HAIR_SOLVER_ROD;
#define HAIR_SIM_LEAVE return false
#include "HairShaders/hairSimulateBegin.hlsli"
#undef HAIR_SIM_LEAVE
    t_instanceIndex = instanceIndex;
    t_rank = rank;
    t_pointCount = pointCount;
    t_base = base;
    t_keepsFrames = keepsFrames;
    t_keepShape = keepShape;
    t_guideState = guideState;
    t_guideBlend = guideBlend;
    t_restBase = restBase;
    t_restRow = restRow;
    t_tracing = tracing;
    t_traceCursor = traceCursor;
    t_traceCapacity = traceCapacity;
    t_followRestPosition = follow.restPosition;
    t_followRestBasis0 = follow.restBasis[0];
    t_followRestBasis1 = follow.restBasis[1];
    t_followRestBasis2 = follow.restBasis[2];
    t_followPosition = follow.position;
    t_followBasis0 = follow.basis[0];
    t_followBasis1 = follow.basis[1];
    t_followBasis2 = follow.basis[2];
    t_followScale = follow.scale;
    t_previousPosition = previousFollow.position;
    t_previousBasis0 = previousFollow.basis[0];
    t_previousBasis1 = previousFollow.basis[1];
    t_previousBasis2 = previousFollow.basis[2];
    t_previousScale = previousFollow.scale;
    t_pins = rig.pins;
    t_reset = reset;
    t_promoted = promoted;
    t_gridPoints = gridPoints;
    t_gridPicSum = gridPicSum;
    t_gridPressureSum = gridPressureSum;
    t_fieldPoints = fieldPoints;
    t_fieldRelativeMax = fieldRelativeMax;
    t_airPoints = airPoints;
    t_airSum = airSum;
    t_airSquares = airSquares;
    t_leewardPoints = leewardPoints;
    t_leewardSum = leewardSum;
    t_innerPoints = innerPoints;
    t_innerForce = innerForce;
    t_outerForce = outerForce;
    t_airTaken = airTaken;
    t_porousAir = porousAir;
    t_airTakenSteps = airTakenSteps;
    t_rootShift = rootShift;
    t_rootMove = rootMove;
    t_advance = advance;
    t_solidColliders = solidColliders;
    t_coverPins = coverPins;
    t_colliderMask = colliderMask;
    t_unmaskedColliders = unmaskedColliders;
    t_colliderTravel = colliderTravel;
    t_wasAsleep = wasAsleep;
    t_asleep = asleep;
    t_broadCheck = broadCheck;
    t_broadMisses = broadMisses;
    t_broadClosest = broadClosest;
    t_covered = covered;
    t_rootRotation = float4(rootRotation.v, rootRotation.w);
    t_previousRootRotation = float4(previousRootRotation.v, previousRootRotation.w);
    t_askedSubsteps = askedSubsteps;
    t_substepCount = substepCount;
    t_slide = slide;
    t_clampReaction = clampReaction;
    t_tieWorst = tieWorst;
    t_substepSeconds = substepSeconds;
    t_drag = drag;
    t_dragShare = dragShare;
    t_alongDragShare = alongDragShare;
    t_gravityStep = gravityStep;
    t_stretchCompliance = stretchCompliance;
    t_carried = carried;
    t_rodBendCompliance = rodParameters.bendCompliance;
    t_rodTwistRatio = rodParameters.twistRatio;
    t_rodInverseStepSquared = rodParameters.inverseStepSquared;
    t_rodSubstepSeconds = rodParameters.substepSeconds;
    t_rodForceScale = rodParameters.forceScale;
    t_rodScale = rodParameters.scale;
    t_rodMargin = rodParameters.margin;
    t_rodStaticFriction = rodParameters.staticFriction;
    t_rodKineticFriction = rodParameters.kineticFriction;
    t_rodFrictionSolve = rodParameters.frictionSolve;
    t_rodMaterialLength = rodParameters.materialLength;
    t_staticFriction = staticFriction;
    t_kineticFriction = kineticFriction;
    t_collisionMargin = collisionMargin;
    t_frictionSolve = frictionSolve;
    t_frictionSlides = frictionSlides;
    t_stretchReleases = stretchReleases;
    t_frictionOvershoots = frictionOvershoots;
    t_clampedPoints = clampedPoints;
    t_countTunnels = countTunnels;
    t_segmentContacts = segmentContacts;
    t_tunnels = tunnels;
    t_contactReleases = contactReleases;
    t_contactResolves = contactResolves;
    t_contactAdmissions = contactAdmissions;
    t_solvePenetration = solvePenetration;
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
    t_headPosed = headPosed;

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
    gsT_Misses[slot] = 0u;
    gsT_Closest[slot] = HairTeamOrdered(1.0e6f);
    gsT_Penetration[slot] = 0u;
    return true;
}

// The guide's frame after its substeps (its thread, when HairTeamBegin took it).
void HairTeamEnd(uint groupIndex, HairInstanceGPU instance, HairSimFrameGPU sim)
{
    const uint slot = groupIndex;
    const bool rod = true;
    const bool framed = true;
    const uint instanceIndex = t_instanceIndex;
    const uint rank = t_rank;
    RWStructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    StructuredBuffer<HairGuideBinding> guideBindings = ResourceDescriptorHeap[HAIR_GUIDE_BINDINGS];
    const HairGuideBinding binding = guideBindings[instance.guideBase + rank];
    const uint pointCount = t_pointCount;
    const uint base = t_base;
    const bool keepsFrames = t_keepsFrames;
    const bool keepShape = t_keepShape;
    const uint guideState = t_guideState;
    RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    const uint restBase = t_restBase;
    RWStructuredBuffer<uint> simTrace = ResourceDescriptorHeap[HAIR_SIM_TRACE];
    const bool tracing = t_tracing;
    uint traceCursor = t_traceCursor;
    const uint traceCapacity = t_traceCapacity;
    const HairRootFollow follow = HairTeamFollow(false);
    const HairRigGuide rig = HairTeamRig();
    const bool reset = t_reset;
    const bool promoted = t_promoted;
    const uint gridPoints = t_gridPoints;
    const float gridPicSum = t_gridPicSum;
    const float gridPressureSum = t_gridPressureSum;
    const uint fieldPoints = t_fieldPoints;
    const float fieldRelativeMax = t_fieldRelativeMax;
    const uint airPoints = t_airPoints;
    const float airSum = t_airSum;
    const float airSquares = t_airSquares;
    const uint leewardPoints = t_leewardPoints;
    const float leewardSum = t_leewardSum;
    const uint innerPoints = t_innerPoints;
    const float innerForce = t_innerForce;
    const float outerForce = t_outerForce;
    const float airTaken = t_airTaken;
    const bool porousAir = t_porousAir;
    const float airTakenSteps = t_airTakenSteps;
    const float3 rootShift = t_rootShift;
    const float3 rootMove = t_rootMove;
    const bool advance = t_advance;
    uint pointIndex;
    const uint solidColliders = t_solidColliders;
    const uint2 coverPins = t_coverPins;
    const uint colliderMask = t_colliderMask;
    const bool wasAsleep = t_wasAsleep;
    const bool asleep = t_asleep;
    const bool broadCheck = t_broadCheck;
    const uint broadMisses = t_broadMisses + gsT_Misses[slot];
    const float broadClosest = min(t_broadClosest, HairTeamUnordered(gsT_Closest[slot]));
    const uint2 covered = t_covered;
    RWStructuredBuffer<float4> guideFrames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES];
    const HairQuat rootRotation = HairQuatMake(t_rootRotation.xyz, t_rootRotation.w);
    const uint substepCount = t_substepCount;
    float slide = t_slide;
    const float3 clampReaction = t_clampReaction;
    const float tieWorst = t_tieWorst;
    const float substepSeconds = t_substepSeconds;
    const bool frictionSolve = t_frictionSolve;
    const uint frictionSlides = t_frictionSlides;
    const uint stretchReleases = t_stretchReleases;
    const uint frictionOvershoots = t_frictionOvershoots;
    const uint clampedPoints = t_clampedPoints + gsT_Clamped[slot];
    const bool countTunnels = t_countTunnels;
    const uint segmentContacts = t_segmentContacts;
    const uint tunnels = t_tunnels + gsT_Tunnels[slot];
    const uint contactReleases = t_contactReleases;
    const uint contactResolves = t_contactResolves;
    const uint contactAdmissions = t_contactAdmissions;
    const float solvePenetration = max(t_solvePenetration, asfloat(gsT_Penetration[slot]));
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
void HairTeamStretchPass(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> simScratch, uint pass)
{
    const bool rod = true;
    const uint base = t_base;
    const uint pointCount = t_pointCount;
    const HairRigGuide rig = HairTeamRig();
    const HairRootFollow follow = HairTeamFollow(false);
    const bool frictionSolve = t_frictionSolve;
    const bool stretchBound = true;
    const bool stretchMeasure = true;
    const float stretchCompliance = t_stretchCompliance;
    const uint colliderMask = t_colliderMask;
    const float frameShare = 0.0f; // (friction through the solve only, which is HairSimulateRodCS's)
    const float collisionMargin = t_collisionMargin;
    const float staticFriction = t_staticFriction;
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
    for (constraint = 1u; constraint + 1u < pointCount; ++constraint)
    {
        const HairGuidePoint lower = guidePoints[base + constraint];
        const HairGuidePoint upper = guidePoints[base + constraint + 1u];
        const float3 delta = upper.position - lower.position;
        const float3 restDelta = upper.rigid - lower.rigid;
        // Step S7: pins are anchors too (and a segment between two is not measured: a sliding tie stretches it).
        const bool lowerPinned = constraint == 1u || HairRodBit(rig.pins, constraint);
        const bool upperPinned = HairRodBit(rig.pins, constraint + 1u);
        if (stretchMeasure && !(lowerPinned && upperPinned))
        {
            strainBefore = max(strainBefore, HairRodSegmentStrain(lower.position, upper.position, length(restDelta)));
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
    for (constraint = pointCount - 2u; constraint >= 1u && !boundedPass; --constraint)
    {
        const HairGuidePoint lower = guidePoints[base + constraint];
        HairGuidePoint upper = guidePoints[base + constraint + 1u];
        const float3 normal = HairSafeNormalizeOrRest(upper.position - lower.position, upper.rigid - lower.rigid, follow.basis[2]);
        float multiplier;
        if (g_HairDragInSolve || pinnedGuide)
        {
            // Stage 4 M1: the point's inverse mass in the back substitution (the bounded path's arithmetic).
            const float upperWeight = HairRodBit(rig.pins, constraint + 1u) ? 0.0f : g_HairDragInSolve ? HairRodSolveWeight(simScratch, base + constraint + 1u) : 1.0f;
            multiplier = upper.scratch1 + upperWeight * dot(normal, normalAfter) * multiplierAfter / upper.scratch0;
            upper.position += (normal * multiplier - normalAfter * multiplierAfter) * upperWeight;
        }
        else
        {
            multiplier = upper.scratch1 + dot(normal, normalAfter) * multiplierAfter / upper.scratch0;
            upper.position += normal * multiplier - normalAfter * multiplierAfter;
        }
        guidePoints[base + constraint + 1u].position = upper.position;
        normalAfter = normal;
        multiplierAfter = multiplier;
    }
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

// Step S12d: a guide's root frames (this frame's and the previous one's), which the solve's points need to put their rigid poses back:
// kept in scratch rows of the guide's kinematic points that nothing else uses (point 0's first nine, point 1's seventh to ninth).
void HairTeamStoreFollow(RWStructuredBuffer<float4> scratch, uint base, HairRootFollow follow, HairRootFollow previousFollow)
{
    const uint a = HairRodScratchSlot(base);
    const uint b = HairRodScratchSlot(base + 1u);
    scratch[a] = float4(follow.restPosition, follow.scale);
    scratch[a + 1u] = float4(follow.restBasis[0], 0.0f);
    scratch[a + 2u] = float4(follow.restBasis[1], 0.0f);
    scratch[a + 3u] = float4(follow.restBasis[2], 0.0f);
    scratch[a + 4u] = float4(follow.position, 0.0f);
    scratch[a + 5u] = float4(follow.basis[0], 0.0f);
    scratch[a + 6u] = float4(follow.basis[1], 0.0f);
    scratch[a + 7u] = float4(follow.basis[2], 0.0f);
    scratch[a + 8u] = float4(previousFollow.position, previousFollow.scale);
    scratch[b + 6u] = float4(previousFollow.basis[0], 0.0f);
    scratch[b + 7u] = float4(previousFollow.basis[1], 0.0f);
    scratch[b + 8u] = float4(previousFollow.basis[2], 0.0f);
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

// A guide's chunks for its solve (points 2 .. n - 1): runs of at most a wave of lanes, each run the lanes of one wave, so that a point's
// rows and contact reach the neighbours that need them by WaveReadLaneAt. A run after the first takes two lanes more for the points that
// overlap the run before it (from the root) or after it (from the tip).
uint HairTeamChunks(uint n)
{
    const uint points = n - 2u;
    return points <= HAIR_TEAM_WAVE ? 1u : 1u + (points - HAIR_TEAM_WAVE + HAIR_TEAM_WAVE - 3u) / (HAIR_TEAM_WAVE - 2u);
}

// Lane `lane` of chunk k of a guide of n points: its point `i`, whether the lane holds one, and whether the point's result is the chunk's
// to write (`writes`; the other lanes are the neighbour chunk's overlap). `fromRoot`: the sweep from the root reads the two points before
// each one (chunk k > 0 starts two points early); otherwise the sweep from the tip reads the two after (chunk k > 0 ends two points late).
bool HairTeamChunkPoint(uint n, uint k, uint lane, bool fromRoot, out uint i, out bool writes)
{
    if (fromRoot)
    {
        const uint own = k == 0u ? 2u : 2u + HAIR_TEAM_WAVE + (k - 1u) * (HAIR_TEAM_WAVE - 2u); // the chunk's first own point
        const uint first = k == 0u ? own : own - 2u;
        const uint last = min(n - 1u, first + HAIR_TEAM_WAVE - 1u);
        i = first + lane;
        writes = i <= last && i >= own;
        return i <= last;
    }
    const uint end = n - 1u - (k == 0u ? 0u : HAIR_TEAM_WAVE + (k - 1u) * (HAIR_TEAM_WAVE - 2u)); // the chunk's last own point
    const uint span = k == 0u ? HAIR_TEAM_WAVE : HAIR_TEAM_WAVE - 2u;                           // its own points at most
    const uint start = end + 1u > span + 2u ? end + 1u - span : 2u;
    i = start + lane;
    writes = i <= end;
    return i <= (k == 0u ? end : end + 2u);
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

// The chunk table of this round's solving guides (two barriers).
void HairTeamSolveChunks(bool solving, uint slotMine, uint groupIndex)
{
    if (groupIndex == 0u)
    {
        gsT_ChunkCount = 0u;
    }
    AllMemoryBarrierWithGroupSync();
    if (solving)
    {
        const uint chunks = HairTeamChunks(t_pointCount);
        uint first;
        InterlockedAdd(gsT_ChunkCount, chunks, first);
        for (uint k = 0u; k < chunks; ++k)
        {
            gsT_Chunk[first + k] = slotMine | (k << 8u);
        }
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
        const uint rounds = (gsT_ChunkCount + HAIR_TEAM_WAVES - 1u) / HAIR_TEAM_WAVES;
        uint round;

        // From the root: each point's contact, rows and blocks (its diagonal, the blocks to its parent and grandparent, its right side), its
        // parent's and grandparent's rows and contacts by lane. The diagonal's lower triangle goes in the point's row where HairRodSolve
        // keeps its factor (rigid and previousRigid among them: put back by the last sweep), the rest in its scratch rows.
        for (round = 0u; round < rounds; ++round)
        {
            const uint chunk = round * HAIR_TEAM_WAVES + wave;
            const uint slot = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] & 255u : 0u;
            const uint k = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] >> 8u : 0u;
            uint i = 2u;
            bool writes = false;
            const bool holds = chunk < gsT_ChunkCount && HairTeamChunkPoint(gsT_Count[slot], k, lane, true, i, writes);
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
            for (uint i = 2u; i < t_pointCount; ++i)
            {
                HairGuidePoint state = guidePoints[base + i];
                const uint row = HairRodScratchSlot(base + i);
                HairBlock4 diagonal;
                diagonal.r0 = float4(state.scratch0, state.scratch1, asfloat(state.guideState), state.previousRigid.y);
                diagonal.r1 = float4(state.scratch1, state.solverSeconds, state.previousRigid.x, state.previousRigid.z);
                diagonal.r2 = float4(asfloat(state.guideState), state.previousRigid.x, state.rigid.x, state.rigid.y);
                diagonal.r3 = float4(state.previousRigid.y, state.previousRigid.z, state.rigid.y, state.rigid.z);
                HairBlock4 nearBlock;
                nearBlock.r0 = simScratch[row];
                nearBlock.r1 = simScratch[row + 1u];
                nearBlock.r2 = simScratch[row + 2u];
                nearBlock.r3 = simScratch[row + 3u];
                const float4 rhs = simScratch[row + 4u];
                HairBlock4 farBlock;
                farBlock.r0 = simScratch[row + 6u];
                farBlock.r1 = simScratch[row + 7u];
                farBlock.r2 = float4(0.0f, 0.0f, 0.0f, 0.0f);
                farBlock.r3 = simScratch[row + 8u];
                HairBlock4 lNear;
                HairBlock4 lDiag;
                float4 y;
                HairFactorRow4(diagonal, nearBlock, farBlock, rhs, lDiag1, lBefore1, y1, lDiag2, y2, lNear, lDiag, y);
                state.scratch0 = lDiag.r0.x;
                state.scratch1 = lDiag.r1.x;
                state.solverSeconds = lDiag.r1.y;
                state.guideState = asuint(lDiag.r2.x);
                state.previousRigid = float3(lDiag.r2.y, lDiag.r2.z, lDiag.r3.x);
                state.rigid = float3(lDiag.r3.y, lDiag.r3.z, lDiag.r3.w);
                guidePoints[base + i] = state;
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
        // From the tip: each point's block to its grandchild, transposed (its own rows against the grandchild's rows at it, by lane).
        for (round = 0u; round < rounds; ++round)
        {
            const uint chunk = round * HAIR_TEAM_WAVES + wave;
            const uint slot = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] & 255u : 0u;
            const uint k = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] >> 8u : 0u;
            uint i = 2u;
            bool writes = false;
            const bool holds = chunk < gsT_ChunkCount && HairTeamChunkPoint(gsT_Count[slot], k, lane, false, i, writes);
            HairRodContact contact = HairRodNoContact();
            HairRodRows rows = (HairRodRows)0;
            if (holds)
            {
                HairTeamColliderShift(slot);
                const HairRodParameters p = HairTeamSolveParameters(slot);
                float3 prescribed;
                float3 normalA;
                float3 normalB;
                float bendCompliance;
                HairTeamSolvePoint(guidePoints, simScratch, guideFrames, rodRests, guideRest, slot, i, p, HairTeamReleased(slot), contact, prescribed, normalA,
                    normalB, rows, bendCompliance);
            }
            HairGrad4 next2Grand = HairTeamShuffleGrad(rows.grand, min(lane + 2u, HAIR_TEAM_WAVE - 1u));
            if (!writes)
            {
                continue;
            }
            if (i + 2u >= gsT_Count[slot])
            {
                next2Grand = (HairGrad4)0;
            }
            const HairBlock4 farAfterT = HairBlock4Transpose(HairGrad4Outer(next2Grand, rows.own, contact));
            // (Its column 2 is zero, as the far block's row 2 is.)
            const uint row = HairRodScratchSlot(gsT_Base[slot] + i);
            simScratch[row + 6u] = float4(farAfterT.r0.x, farAfterT.r0.y, farAfterT.r0.w, farAfterT.r1.x);
            simScratch[row + 7u] = float4(farAfterT.r1.y, farAfterT.r1.w, farAfterT.r2.x, farAfterT.r2.y);
            simScratch[row + 8u] = float4(farAfterT.r2.w, farAfterT.r3.x, farAfterT.r3.y, farAfterT.r3.w);
        }
        AllMemoryBarrierWithGroupSync();
        // The guide's thread: the multipliers from the tip (HairBackRow4), each into its point's fifth scratch row.
        if (solving)
        {
            const uint base = t_base;
            float4 lambda1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
            float4 lambda2 = lambda1;
            HairBlock4 nearAfter = HairBlock4Zero();
            for (uint i = t_pointCount - 1u; i >= 2u; --i)
            {
                const HairGuidePoint state = guidePoints[base + i];
                const uint row = HairRodScratchSlot(base + i);
                HairBlock4 lDiag;
                lDiag.r0 = float4(state.scratch0, 0.0f, 0.0f, 0.0f);
                lDiag.r1 = float4(state.scratch1, state.solverSeconds, 0.0f, 0.0f);
                lDiag.r2 = float4(asfloat(state.guideState), state.previousRigid.x, state.previousRigid.y, 0.0f);
                lDiag.r3 = float4(state.previousRigid.z, state.rigid.x, state.rigid.y, state.rigid.z);
                const float4 a = simScratch[row + 6u];
                const float4 b = simScratch[row + 7u];
                const float4 c = simScratch[row + 8u];
                HairBlock4 farAfterT;
                farAfterT.r0 = float4(a.x, a.y, 0.0f, a.z);
                farAfterT.r1 = float4(a.w, b.x, 0.0f, b.y);
                farAfterT.r2 = float4(b.z, b.w, 0.0f, c.x);
                farAfterT.r3 = float4(c.y, c.z, 0.0f, c.w);
                HairBlock4 lNear;
                lNear.r0 = simScratch[row];
                lNear.r1 = simScratch[row + 1u];
                lNear.r2 = simScratch[row + 2u];
                lNear.r3 = simScratch[row + 3u];
                const float4 lambda = HairBackRow4(lDiag, simScratch[row + 4u], nearAfter, lambda1, farAfterT, lambda2);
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
            const uint chunk = round * HAIR_TEAM_WAVES + wave;
            const uint slot = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] & 255u : 0u;
            const uint k = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] >> 8u : 0u;
            uint i = 2u;
            bool writes = false;
            const bool holds = chunk < gsT_ChunkCount && HairTeamChunkPoint(gsT_Count[slot], k, lane, false, i, writes);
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
            const uint chunk = round * HAIR_TEAM_WAVES + wave;
            const uint slot = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] & 255u : 0u;
            const uint k = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] >> 8u : 0u;
            uint i = 2u;
            bool writes = false;
            if (chunk >= gsT_ChunkCount || !HairTeamChunkPoint(gsT_Count[slot], k, lane, false, i, writes) || !writes)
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
                const uint chunk = round * HAIR_TEAM_WAVES + wave;
                const uint slot = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] & 255u : 0u;
                const uint k = chunk < gsT_ChunkCount ? gsT_Chunk[chunk] >> 8u : 0u;
                uint i = 2u;
                bool writes = false;
                if (chunk >= gsT_ChunkCount || (gsT_Flags[slot] & HAIR_TEAM_UNDO) == 0u || !HairTeamChunkPoint(gsT_Count[slot], k, lane, false, i, writes) || !writes)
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
    // Each frame's terms (HairRodUpdateFrames' sweep from the tip): its bend's twist load, its joint's coupling and residual.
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
    if (framing)
    {
        const uint slot = groupIndex;
        const uint base = t_base;
        const uint last = t_pointCount - 2u;
        float nextCoupling = 0.0f;
        float nextResidual = 0.0f;
        float nextPivot = 1.0f;
        float nextReduced = 0.0f;
        uint k;
        for (k = last; k >= 1u; --k)
        {
            const float4 terms = simScratch[HairRodScratchSlot(base + k) + 3u];
            const bool heldFrame = (k <= 1u || HairRodBit(t_pins, k)) && HairRodBit(t_pins, k + 1u);
            const float pivot = terms.x + terms.z + nextCoupling + (heldFrame ? 1.0e30f : 0.0f) - (k < last ? nextCoupling * nextCoupling / nextPivot : 0.0f);
            const float reduced = terms.y - terms.z * terms.w + nextCoupling * nextResidual + (k < last ? nextCoupling * nextReduced / nextPivot : 0.0f);
            guidePoints[base + k].scratch0 = pivot;
            guidePoints[base + k].scratch1 = reduced;
            nextCoupling = terms.z;
            nextResidual = terms.w;
            nextPivot = pivot;
            nextReduced = reduced;
        }
        float turn = 0.0f;
        for (k = 1u; k <= last; ++k)
        {
            const float coupling = simScratch[HairRodScratchSlot(base + k) + 3u].z;
            turn = (guidePoints[base + k].scratch1 + coupling * turn) / guidePoints[base + k].scratch0;
            turn = turn == turn ? turn : 0.0f;
            largest = max(largest, abs(turn));
            guidePoints[base + k].scratch1 = turn;
        }
        gsT_Flags[slot] = largest > HAIR_ROD_FRAMES_SEARCH_ABOVE ? gsT_Flags[slot] | HAIR_TEAM_SEARCH : gsT_Flags[slot] & ~HAIR_TEAM_SEARCH;
    }
    AllMemoryBarrierWithGroupSync();
    // Every frame turned (the root's turned onto its segment).
    for (t0 = 0u; t0 < taskRounds; ++t0)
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
    const uint instanceIndex = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x].instanceIndex;
    const HairInstanceGPU instance = instances[instanceIndex];
    const HairSimFrameGPU sim = simFrame[0];
    g_HairScratchShift = instance.simScratchBase - instance.guidePointBase;
    g_HairFieldFaces = (sim.testFlags & HAIR_SIM_TEST_FIELD_FACES) != 0u;
    g_HairDragInSolve = false; // (the physical drag is HairSimulateRodCS's)
    const HairAirSource airSource = HairMakeAirSource(sim, HAIR_WIND_FRAME, instanceIndex);
    const uint colliderCount = min(instance.colliderListCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    const bool advance = sim.stepCount != 0u;
    const float shapeCompliance = sim.shapeCompliance;
    const bool goalOutside = (sim.testFlags & HAIR_SIM_TEST_GOAL_OUTSIDE) != 0u;
    const bool countTunnels = (sim.testFlags & HAIR_SIM_TEST_COUNT_TUNNELS) != 0u && advance;
    const uint slotMine = groupIndex;
    bool running = live && t_substepCount != 0u;
    if (running)
    {
        HairTeamStoreFollow(simScratch, t_base, HairTeamFollow(false), HairTeamFollow(true)); // (for the solve's rigid poses)
    }
    AllMemoryBarrierWithGroupSync();
    const bool headPosed = gsT_HeadPosed != 0u;
    const HairRodPose headEnd = HairTeamHeadEnd();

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
                t_gravityStep = sim.gravity * (t_substepSeconds * t_substepSeconds);
                t_stretchCompliance = sim.stretchCompliance / (t_substepSeconds * t_substepSeconds);
                t_carried = (1.0f - saturate(sim.inertiaScale)) * ((float)t_ticks / (float)t_tickTotal);
                t_rodInverseStepSquared = 1.0f / (t_substepSeconds * t_substepSeconds);
                t_rodSubstepSeconds = t_substepSeconds;
                ++t_workSweeps; // (the kept state: below, by every thread)
                t_slideSaved = t_slide;
                t_airTakenSaved = t_airTakenSteps;
            }
            const float time = guarded ? sim.time + t_guardFrameSeconds * ((float)tickEnd / (float)t_tickTotal)
                                       : sim.time + (float)(t_substep + 1u) * t_substepSeconds;
            previousFrameShare = guarded ? (float)t_tick / (float)t_tickTotal : (float)t_substep / (float)t_substepCount;
            const HairRodPose headPose = HairRodPoseLerp(HairTeamHeadStart(slotMine), headEnd, frameShare);
            substepRoot = HairQuatNlerp(HairQuatMake(t_previousRootRotation.xyz, t_previousRootRotation.w), HairQuatMake(t_rootRotation.xyz, t_rootRotation.w),
                frameShare);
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

        // 2r. The integration (each point's parent as the substep starts: read before any point of the round moves).
        if (advance)
        {
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint i;
                const bool task = HairTeamTask(t0, groupIndex, true, slot, i) && i >= 2u && !HairRodBit(gsT_Pins[slot], i);
                const uint base = gsT_Base[slot];
                float3 parentPosition = float3(0.0f, 0.0f, 0.0f);
                if (task)
                {
                    const HairGuidePoint parent = guidePoints[base + i - 1u];
                    parentPosition = i == 2u || HairRodBit(gsT_Pins[slot], i - 1u) ? parent.solverPrevious : parent.position;
                }
                AllMemoryBarrierWithGroupSync();
                if (!task)
                {
                    continue;
                }
                const float4 part = gsT_Part[slot];
                const float4 dragPart = gsT_Drag[slot];
                const float substepSeconds = part.w;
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
                    float3 goal = headPosed ? HairRodPosePoint(HairTeamHeadStart(slot), headEnd, HairTeamHeadPose(slot), state.previousRigid + rootShift, state.rigid, share)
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
            if (cooperative)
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
                g_HairColliderShift = t_rootShift;
                g_HairColliderShiftLength = length(t_rootShift);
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
                    const uint releases = HairRodSolve(guidePoints, simScratch, guideFrames, rodRests, guideRest, t_restBase, t_base, t_restRow, t_pointCount,
                        HairTeamFollow(false), HairTeamFollow(true), HairTeamParameters(), t_colliderMask, frameShare, simTrace, HAIR_INVALID_INDEX,
                        released, solve + 1u == HAIR_ROD_CONTACT_SOLVES, substepAdmissions, overshoots, t_pins, HAIR_INVALID_INDEX, 0u, clampReaction);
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
            if (!cooperative)
            {
                if (stretching)
                {
                    HairTeamStretchPass(guidePoints, simScratch, pass);
                    if (t_guarded && !t_guardFutile && pass + 1u >= HAIR_STRETCH_PASSES)
                    {
                        const float next = HairRodGuardStrain(guidePoints, t_base, t_pointCount, t_pins);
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

            // Stretch (HairSimulate's step 5; one pass): each constraint c = point - 1 worked out at its upper point (its normal, the
            // normals beside it, its row's terms, its strain before the pass: HairSimulate's forward loop has the arithmetic), the
            // tridiagonal recurrences on the guide's thread, then each point's move. A pass that starts above the bound's threshold
            // keeps the moves (first scratch row) and tries shares of them (HairTeamMeasure).
            for (t0 = 0u; t0 < taskRounds; ++t0)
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
            AllMemoryBarrierWithGroupSync();
            uint bound = 0u;
            if (stretching)
            {
                // The forward elimination and the multipliers from the tip (HairSimulate's loops, on the terms above).
                const uint base = t_base;
                const uint pointCount = t_pointCount;
                float pivotBefore = 1.0f;
                float solvedBefore = 0.0f;
                uint constraint;
                for (constraint = 1u; constraint + 1u < pointCount; ++constraint)
                {
                    const float4 terms = simScratch[HairRodScratchSlot(base + constraint + 1u) + 3u];
                    const bool lowerFree = !(constraint == 1u || HairRodBit(t_pins, constraint));
                    const bool upperFree = !HairRodBit(t_pins, constraint + 1u);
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
                const float strainBefore = asfloat(gsT_Strain[slotMine]);
                const bool boundedPass = strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE; // (friction through the solve: HairSimulateRodCS)
                float multiplierAfter = 0.0f;
                for (constraint = pointCount - 2u; constraint >= 1u; --constraint)
                {
                    const uint row = HairRodScratchSlot(base + constraint + 1u);
                    const float upperWeight = HairRodBit(t_pins, constraint + 1u) ? 0.0f : 1.0f;
                    const float pivot = guidePoints[base + constraint + 1u].scratch0;
                    const float solved = guidePoints[base + constraint + 1u].scratch1;
                    const float multiplier = solved + upperWeight * simScratch[row + 3u].w * multiplierAfter / pivot;
                    simScratch[row + 4u].x = multiplier;
                    multiplierAfter = multiplier;
                }
                if (boundedPass)
                {
                    ++t_workSweeps; // the moves applied
                    gsT_Flags[slotMine] |= HAIR_TEAM_BOUND;
                    bound = 1u;
                }
            }
            bound = HairTeamAny(bound, groupIndex);
            // Each point's move: the direct path, or kept for the bound.
            for (t0 = 0u; t0 < taskRounds; ++t0)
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
            g_HairColliderShift = t_rootShift;
            g_HairColliderShiftLength = length(t_rootShift);
            bool retry = false;
            const float endStrain = asfloat(gsT_Strain[slotMine]);
            ++t_workSweeps;
            if (t_guarded && endStrain > HAIR_ROD_GUARD_TOLERANCE)
            {
                if (!t_guardFutile)
                {
                    const float partTravel = t_colliderTravel * ((float)t_ticks / (float)t_tickTotal);
                    t_guardFutile = HairRodGuardStartedInside(simScratch, t_base, t_colliderMask, frameShare, HAIR_ROD_GUARD_INSIDE + partTravel);
                    if (!t_guardFutile && HairRodGuardStartedSqueezed(simScratch, t_base, t_pointCount, t_pins, t_colliderMask, frameShare,
                            t_collisionMargin, HAIR_ROD_GUARD_SQUEEZE_BAND + partTravel))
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
        if (!cooperative && framing)
        {
            for (uint iteration = 0u; iteration < HAIR_ROD_TWIST_ITERATIONS; ++iteration)
            {
                turned = HairRodUpdateFrames(guidePoints, guideFrames, rodRests, guideRest, t_restBase, t_base, t_restRow, t_pointCount, substepRoot,
                    HairTeamParameters(), t_followBasis2, true, t_pins, energy);
                ++t_twistIterations;
                t_workSweeps += 2u;
                if (turned <= HAIR_ROD_TWIST_TOLERANCE)
                {
                    break;
                }
            }
            framing = false;
        }
        for (uint iteration = 0u; cooperative; ++iteration)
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
                framing = turned > HAIR_ROD_TWIST_TOLERANCE && iteration + 1u < HAIR_ROD_TWIST_ITERATIONS;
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
        HairTeamEnd(groupIndex, instance, sim);
    }
}

#endif // HAIR_SIMULATE_TEAM_HLSLI
