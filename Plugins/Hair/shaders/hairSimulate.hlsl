// Guide simulation: one dispatch over every simulated instance (HairSimGroup: each thread group is 64 guides of one
// instance, and only the guide levels that can hold a simulated guide are covered), one thread per guide (a
// guide-capable strand, by rank), with a serial loop over the guide's points. The state is HairGuidePoint rows in world space, so root motion gives inertia.
//
// Simulation LOD: a thread whose guide the instance's simulation level does not ask for (HairGuideIsSimulated), and that
// is not still being demoted, returns after reading four rows (the instance, the guide's binding, its point range and
// its first point): hairGuideLevels.hlsl evaluates that guide from its parents. A guide the level newly asks for is
// simulated from the state its rows hold, which that pass kept ready (position, and a velocity in solverPrevious).
// This pass keeps each guide's blend state (HAIR_GUIDE_STATE_*) in its row 0; the pull itself is that pass's.
//
// An instance is only simulated while a view shows it. One that starts (HAIR_SIM_FLAG_RESET) puts its guides on their
// rigid pose, at rest. One that starts again after it was simulated before (HAIR_SIM_FLAG_KEEP_SHAPE as well) has the
// shape it was left in in its rows: a guide the solver owned then, and that the level still asks for, starts at rest in
// that shape, each point at the offset from its rigid pose that it had; the others are left to the guide-level pass.
//
// A frame takes stepCount fixed steps of `substeps` substeps each, and a guide whose root or whose fastest point
// travels far in the frame divides the same time into more substeps (HAIR_SIM_SUBSTEP_TRAVEL). One substep, for a
// guide of n points:
//   1. Points 0 and 1 are kinematic: they sit on the rest shape in the root's frame, which fixes the root's position
//      and the direction the strand leaves it. Across the frame's substeps they go from where the last frame left
//      them to this frame's root frame.
//   2. The other points are integrated (position Verlet): drag toward the air's velocity (the wind, or rest), gravity.
//   3. Shape: each point is pulled toward where the rest shape puts it in the root's frame (its rigid pose), softly,
//      and more softly toward the tip. That keeps the style: which way each strand leaves the head and falls.
//   4. Bend, from the root to the tip: point i belongs where the rest shape puts it given its two parents,
//      x[i-1] + R * (rest[i] - rest[i-1]), R being the smallest rotation that takes the rest direction of segment
//      (i-2, i-1) in the root's frame to its current direction. That keeps waves and curls wherever the strand hangs.
//      The goal turns with the parent segment, so the correction goes to all three points, by the constraint's
//      gradient: for a straight rest shape it is the usual (1, -2, 1). (Giving it to the child alone, or to the child
//      and the parent alone, leaves a torque with no reaction, and strands then feed themselves energy: they whip
//      apart, or never come to rest.)
//   5. Collision with the instance's capsules, each at the pose it has at this substep, then stretch: distance
//      constraints between neighbours. A strand's stretch constraints form a chain, so the linear system for their
//      multipliers is tridiagonal and is solved exactly (Thomas algorithm), not by sweeps. Three times.
//   6. Collision again, so the substep ends with no point inside a collider, and friction.
// Every constraint is XPBD in its small-step form: one solve per substep, so the multipliers start at zero and none
// are stored. One sweep of the bend constraint is stiff against kinks and weak against long bends, which is what the
// shape pull is for.
//
// A frame that takes no step (its time has not filled one yet) still moves the root and the colliders. The hair goes
// with its root as it is, every point moving as the root does, and one substep of no length follows: steps 1, 5 and 6
// only, and what they move keeps its velocity.

#include "HairShaders/hairCommon.hlsli"

// HairSimulatePass::Record. The entities' rows and the bone palettes are bound by name.
#define HAIR_INSTANCES UintRootConstant0            // StructuredBuffer<HairInstanceGPU>
#define HAIR_CLUSTERS UintRootConstant1             // StructuredBuffer<HairClusterHeader>
#define HAIR_STRANDS UintRootConstant2              // StructuredBuffer<HairStrandRecord>
#define HAIR_ROOT_BINDINGS UintRootConstant3        // StructuredBuffer<HairRootBinding>
#define HAIR_POINTS UintRootConstant5               // StructuredBuffer<HairPackedPoint>
#define HAIR_GUIDE_STRAND_INDICES UintRootConstant6 // StructuredBuffer<uint>
#define HAIR_GUIDE_POINT_RANGES UintRootConstant7   // StructuredBuffer<HairGuidePointRange>
#define HAIR_GUIDE_POINTS UintRootConstant8         // RWStructuredBuffer<HairGuidePoint>
#define HAIR_COLLIDERS UintRootConstant9            // StructuredBuffer<HairColliderGPU>
#define HAIR_SIM_FRAME UintRootConstant10           // StructuredBuffer<HairSimFrameGPU>
#define HAIR_SIM_METRICS UintRootConstant11         // RWStructuredBuffer<uint>
#define HAIR_SIM_GROUP_FIRST UintRootConstant12     // the dispatch's first row of HAIR_SIM_GROUPS
#define HAIR_GUIDE_BINDINGS UintRootConstant13      // StructuredBuffer<HairGuideBinding>
#define HAIR_SIM_GROUPS UintRootConstant14          // StructuredBuffer<HairSimGroup>: a thread group's instance and guides
#define HAIR_SIM_PREVIOUS UintRootConstant15        // StructuredBuffer<HairSimPreviousRow>: HairSimPreviousModel's rows
#define HAIR_SIM_SCRATCH UintRootConstant16         // RWStructuredBuffer<float4>: five per guide row, the rod solver's
#define HAIR_GUIDE_FRAMES UintRootConstant17        // RWStructuredBuffer<float4>: two per guide row, the rod solver's material frames
#define HAIR_GUIDE_ROD_REST UintRootConstant18      // StructuredBuffer<HairGuideRodRest>: the rod solver's rest state
#define HAIR_SIM_TRACE UintRootConstant19           // RWStructuredBuffer<uint>: Hair.SimTrace, float4 rows as four uints (HAIR_SIM_TRACE_*)

// Stretch solves a substep. One leaves about 1e-3 of a segment's length on a calm strand, two 1e-5; the third is for
// roots and colliders that jump (a frame that repeats or skips the entity's motion).
#define HAIR_STRETCH_PASSES 3u

#include "HairShaders/hairRootFrame.hlsli"

typedef HairRootSkinMatrix HairSkinMatrix;

// A collider in world space at the previous frame's pose (0) and this frame's (1), and the transform it follows
// (HAIR_COLLIDER_FRAME_*: an index into the HairColliderFrame pair).
struct HairColliderMotion
{
    float3 a0;
    float3 b0;
    float3 a1;
    float3 b1;
    float radius;
    uint frame;
};

// The rigid motion over the frame of the transform a collider follows (the entity's, or its attach bone's; or the
// instance's body entity's), for the motion of the collider's material point under a point in contact: this frame's
// transform's inverse takes a world point to the colliders' rest space, and `change` (this frame's transform less the
// previous one, the root shift on it) takes that point to how far its material point moves over the frame.
struct HairColliderFrame
{
    float3x3 inverseLinear;
    float3 translation;
    float3x3 changeLinear;
    float3 changeTranslation;
};

float3x3 HairInverse3x3(float3x3 m)
{
    const float3 c0 = cross(m[1], m[2]);
    const float3 c1 = cross(m[2], m[0]);
    const float3 c2 = cross(m[0], m[1]);
    const float determinant = dot(m[0], c0);
    const float inverse = abs(determinant) > 1.0e-20f ? 1.0f / determinant : 0.0f;
    return transpose(float3x3(c0, c1, c2)) * inverse;
}

HairColliderFrame HairMakeColliderFrame(float4x4 transform, float4x4 previousTransform, float3 shift)
{
    HairColliderFrame frame;
    frame.inverseLinear = HairInverse3x3((float3x3)transform);
    frame.translation = transform[3].xyz;
    frame.changeLinear = (float3x3)transform - (float3x3)previousTransform;
    frame.changeTranslation = transform[3].xyz - previousTransform[3].xyz - shift;
    return frame;
}

// How far the material point under `position` moves in one of `substepCount` substeps.
float3 HairColliderSurfaceStep(HairColliderFrame frame, float3 position, uint substepCount)
{
    const float3 rest = mul(position - frame.translation, frame.inverseLinear);
    return (mul(rest, frame.changeLinear) + frame.changeTranslation) / (float)max(substepCount, 1u);
}

// The closest the segment p0 p1 comes to the segment a b (Ericson, "Real-Time Collision Detection", 5.1.9, clamped).
float HairSegmentDistance(float3 p0, float3 p1, float3 a, float3 b)
{
    const float3 d1 = p1 - p0;
    const float3 d2 = b - a;
    const float3 r = p0 - a;
    const float aa = dot(d1, d1);
    const float ee = dot(d2, d2);
    const float ff = dot(d2, r);
    float s = 0.0f;
    float t = 0.0f;
    if (aa > 1.0e-12f && ee > 1.0e-12f)
    {
        const float bb = dot(d1, d2);
        const float cc = dot(d1, r);
        const float denominator = aa * ee - bb * bb;
        s = denominator > 1.0e-12f ? saturate((bb * ff - cc * ee) / denominator) : 0.0f;
        t = (bb * s + ff) / ee;
        if (t < 0.0f || t > 1.0f)
        {
            t = saturate(t);
            s = saturate((t * bb - cc) / aa);
        }
    }
    else if (aa > 1.0e-12f)
    {
        s = saturate(-dot(d1, r) / aa);
    }
    else if (ee > 1.0e-12f)
    {
        t = saturate(ff / ee);
    }
    return distance(p0 + d1 * s, a + d2 * t);
}

// Whether a collider passes through a point in a substep (HAIR_SIM_TEST_COUNT_TUNNELS): the point went from `start` to
// `end` while the capsule went from (a0, b0) to (a1, b1). The point's start is taken with the capsule (a capsule is the
// same shape whatever its turn about its own axis, so the smallest rotation of the axis does), and then: the point began
// outside the capsule (at its surface or beyond, less a tolerance) and is now on the far side of its axis, along a path
// through the capsule's inner half, so the projection puts it out on the wrong side. A point that slides round the
// surface takes a path through its outer half unless it goes round by more than about 120 degrees in one substep.
bool HairTunnelled(float3 start, float3 end, float3 a0, float3 b0, float3 a1, float3 b1, float radius)
{
    const float3 a = a1;
    const float3 b = b1;
    const float3 axis0 = b0 - a0;
    start = dot(axis0, axis0) > 1.0e-12f && dot(b - a, b - a) > 1.0e-12f
        ? a + HairRotateBetween(normalize(axis0), normalize(b - a), start - a0) : start - a0 + a;
    const float3 axis = b - a;
    const float axisSquared = dot(axis, axis);
    const float t = axisSquared > 1.0e-12f ? saturate(dot(start - a, axis) / axisSquared) : 0.0f;
    const float3 outward = start - (a + axis * t);
    if (dot(outward, outward) < radius * radius * 0.81f)
    {
        return false; // inside at the start: not a pass through
    }
    return dot(end - (a + axis * t), outward) < 0.0f && HairSegmentDistance(start, end, a, b) < 0.5f * radius;
}

// Hair.SimTrace's rows are float4 kept as four uints, so that its header can be claimed with an atomic.
void HairTraceStore(RWStructuredBuffer<uint> trace, uint row, float4 value)
{
    trace[4u * row] = asuint(value.x);
    trace[4u * row + 1u] = asuint(value.y);
    trace[4u * row + 2u] = asuint(value.z);
    trace[4u * row + 3u] = asuint(value.w);
}

// Every point's position (and a w) into one row of the substep's trace rows.
void HairTracePositions(RWStructuredBuffer<uint> trace, RWStructuredBuffer<HairGuidePoint> guidePoints, uint base, uint pointCount,
    uint traceRow, uint slot, float w)
{
    for (uint pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
    {
        HairTraceStore(trace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + slot, float4(guidePoints[base + pointIndex].position, w));
    }
}

#include "HairShaders/hairRod.hlsli"
#include "HairShaders/hairCosserat.hlsli"

// The air's velocity at a point: the wind, its speed varying along and across its direction and in time.
float3 HairWind(HairSimFrameGPU sim, float3 position, float time)
{
    const float speedSquared = dot(sim.wind, sim.wind);
    if (speedSquared < 1.0e-12f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    const float3 direction = sim.wind * rsqrt(speedSquared);
    // A gust is a few metres long and is not the same across the wind.
    const float phase = 6.2831853f * (sim.gustFrequency * time - 0.4f * dot(position, direction)) +
        2.1f * dot(position, float3(0.7f, 0.3f, -0.6f));
    const float gust = 0.6f * sin(phase) + 0.4f * sin(2.3f * phase + 1.7f);
    return sim.wind * (1.0f + sim.gustAmplitude * gust);
}

// The body of the solvers' entry points. `solver` (HAIR_SOLVER_*) is a literal in each, so each compiles to its own solver
// only: one shader holding both spent registers enough to halve the current solver's speed.
void HairSimulate(uint3 groupId, uint groupIndex, uint solver)
{
    const bool rod = solver == HAIR_SOLVER_ROD;
    const bool cosserat = solver == HAIR_SOLVER_COSSERAT;
    const bool framed = rod || cosserat; // the solver keeps material frames (Hair.GuideFrames)
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    const HairSimGroup simGroup = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    const uint instanceIndex = simGroup.instanceIndex;
    const HairInstanceGPU instance = instances[instanceIndex];
    const uint rank = simGroup.firstRank + groupIndex;
    if ((instance.simFlags & HAIR_SIM_FLAG_ENABLED) == 0u || instance.guidePointBase == HAIR_INVALID_INDEX ||
        groupIndex >= simGroup.count || rank >= instance.guideCount)
    {
        return;
    }

    // Whether this guide is simulated this frame: the level asks for it, or it was simulated and is being demoted.
    StructuredBuffer<HairGuideBinding> guideBindings = ResourceDescriptorHeap[HAIR_GUIDE_BINDINGS];
    StructuredBuffer<HairGuidePointRange> guidePointRanges = ResourceDescriptorHeap[HAIR_GUIDE_POINT_RANGES];
    RWStructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    const HairGuideBinding binding = guideBindings[instance.guideBase + rank];
    const HairGuidePointRange range = guidePointRanges[instance.guideBase + rank];
    const uint pointCount = range.count;
    const uint base = instance.guidePointBase + range.offset;
    const bool wanted = HairGuideIsSimulated(instance, binding);
    // The rows of an instance that starts hold nothing, or the shape it was left in.
    const bool instanceReset = (instance.simFlags & HAIR_SIM_FLAG_RESET) != 0u;
    const uint storedState = guidePoints[base].guideState;
    const bool keepShape = instanceReset && (instance.simFlags & HAIR_SIM_FLAG_KEEP_SHAPE) != 0u &&
        (storedState & HAIR_GUIDE_STATE_SIMULATED) != 0u;
    uint guideState = instanceReset ? 0u : storedState;
    float guideBlend = guidePoints[base].guideBlend;
    if (!wanted && (guideState & HAIR_GUIDE_STATE_SIMULATED) == 0u)
    {
        if (instanceReset)
        {
            guidePoints[base].guideState = 0u;
        }
        return;
    }

    StructuredBuffer<HairClusterHeader> clusters = ResourceDescriptorHeap[HAIR_CLUSTERS];
    StructuredBuffer<HairStrandRecord> strands = ResourceDescriptorHeap[HAIR_STRANDS];
    StructuredBuffer<HairRootBinding> rootBindings = ResourceDescriptorHeap[HAIR_ROOT_BINDINGS];
    StructuredBuffer<HairPackedPoint> points = ResourceDescriptorHeap[HAIR_POINTS];
    StructuredBuffer<uint> guideStrandIndices = ResourceDescriptorHeap[HAIR_GUIDE_STRAND_INDICES];
    StructuredBuffer<HairColliderGPU> colliders = ResourceDescriptorHeap[HAIR_COLLIDERS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];

    const HairSimFrameGPU sim = simFrame[0];
    const uint strandRow = guideStrandIndices[instance.guideBase + rank];
    const HairStrandRecord strand = strands[instance.strandBase + strandRow];
    const HairClusterHeader cluster = clusters[instance.clusterBase + strand.clusterIndex];
    const uint restBase = instance.pointBase + strand.pointOffset;

    // The trace (hair.trace): whether this guide is the one Hair.SimTrace follows, and how far it has got.
    RWStructuredBuffer<uint> simTrace = ResourceDescriptorHeap[HAIR_SIM_TRACE];
    bool tracing = false;
    uint traceCursor = 0u;
    uint traceCapacity = 0u;
    if (sim.traceMode != HAIR_SIM_TRACE_MODE_OFF)
    {
        tracing = simTrace[0] == HAIR_SIM_TRACE_STATE_TRACING && simTrace[1] == instanceIndex && simTrace[2] == rank &&
            (simTrace[3] == 0u || simTrace[3] == pointCount);
        traceCursor = simTrace[4];
        traceCapacity = (HAIR_SIM_TRACE_ROWS - HAIR_SIM_TRACE_HEADER_ROWS) / (HAIR_SIM_TRACE_POINT_ROWS * max(pointCount, 1u));
    }

    const HairRootBinding rootBinding = rootBindings[instance.strandBase + strandRow];
    StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
    const PerObjectBuffer object = HairSimPreviousModel(perObject[instance.perObjectIndex], simPrevious[instanceIndex]);
    const HairRootFramePair rootFrame = HairMakeRootFramePair(instance, rootBinding, object, sim.frameNumber);
    const float scale = HairModelScale(object.model);
    const HairRootFollow follow = HairMakeRootFollow(rootBinding, rootFrame.current, scale);
    const HairRootFollow previousFollow = HairMakeRootFollow(rootBinding, rootFrame.previous, HairModelScale(object.prevModel));

    // A root that jumped is a teleport: the guide starts again from its rest pose.
    const bool reset = instanceReset ||
        distance(rootFrame.current.position, rootFrame.previous.position) > sim.teleportDistance;

    // The guide's blend state for this frame. A blend that turns round keeps its pull.
    const bool promoted = !reset && (guideState & HAIR_GUIDE_STATE_SIMULATED) == 0u;
    if (reset)
    {
        if (!wanted || (instanceReset && (instance.simFlags & HAIR_SIM_FLAG_KEEP_SHAPE) != 0u && !keepShape))
        {
            // A teleport in a demotion ends it: the guide-level pass puts the guide on what its parents give it. So it
            // does a guide the solver did not own when its instance was left: the level asks for it now, and it is
            // promoted from that in the next frame, like any other.
            guidePoints[base].guideState = 0u;
            return;
        }
        guideState = HAIR_GUIDE_STATE_SIMULATED;
        guideBlend = 0.0f;
    }
    else if (promoted)
    {
        guideState = HAIR_GUIDE_STATE_SIMULATED | HAIR_GUIDE_STATE_CHANGED |
            (sim.promoteSeconds > 0.0f ? HAIR_GUIDE_STATE_PROMOTING : 0u);
        guideBlend = 0.0f;
    }
    else
    {
        const float frameSeconds = sim.stepSeconds * (float)sim.stepCount;
        guideState &= ~HAIR_GUIDE_STATE_CHANGED;
        if (wanted && (guideState & HAIR_GUIDE_STATE_DEMOTING) != 0u)
        {
            guideBlend = HairGuideBlendMirror(guideBlend, sim.demoteSeconds, sim.promoteSeconds);
            guideState = HAIR_GUIDE_STATE_SIMULATED | (sim.promoteSeconds > 0.0f ? HAIR_GUIDE_STATE_PROMOTING : 0u);
        }
        else if (!wanted && (guideState & HAIR_GUIDE_STATE_PROMOTING) != 0u)
        {
            guideBlend = HairGuideBlendMirror(guideBlend, sim.promoteSeconds, sim.demoteSeconds);
            guideState = HAIR_GUIDE_STATE_SIMULATED | HAIR_GUIDE_STATE_DEMOTING;
        }
        else if (!wanted && (guideState & HAIR_GUIDE_STATE_DEMOTING) == 0u)
        {
            guideState |= HAIR_GUIDE_STATE_DEMOTING;
            guideBlend = 0.0f;
        }
        else if ((guideState & (HAIR_GUIDE_STATE_PROMOTING | HAIR_GUIDE_STATE_DEMOTING)) != 0u)
        {
            guideBlend += frameSeconds;
            if ((guideState & HAIR_GUIDE_STATE_PROMOTING) != 0u && guideBlend >= sim.promoteSeconds)
            {
                guideState &= ~HAIR_GUIDE_STATE_PROMOTING;
            }
        }
    }

    // The frame the renderer calls previous is not always the one this guide was last simulated in: the entity's row
    // comes from a published version of the scene, and a frame can bind the version of the frame before again, or skip
    // one. So the root starts each frame from where the simulation left it, and `rootShift` is how far that is from the
    // previous root frame: the previous pose of everything else that follows the entity is moved by it too.
    float3 rootShift = float3(0.0f, 0.0f, 0.0f);
    float3 rootMove = float3(0.0f, 0.0f, 0.0f); // how far the root goes this frame
    float fastest = 0.0f;                       // the guide's fastest point, m/s
    // Whether time passes this frame. A frame whose time has not filled a step yet takes none, and the hair then goes
    // with its root as it is: every point moves as the root does.
    const bool advance = sim.stepCount != 0u;
    uint pointIndex;
    for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
    {
        const float3 rest = HairDecodePointPosition(cluster, points[restBase + pointIndex]);
        HairGuidePoint state = guidePoints[base + pointIndex];
        // The shape the instance was left in, as each point's offset from the rigid pose it had then.
        const float3 keptOffset = keepShape ? state.position - state.rigid : float3(0.0f, 0.0f, 0.0f);
        state.rigid = HairFollowRoot(follow, rest);
        state.previousRigid = HairFollowRoot(previousFollow, rest);
        if (pointIndex == 0u)
        {
            state.guideState = guideState;
            state.guideBlend = guideBlend;
        }
        else if (pointIndex == 1u)
        {
            // A guide that goes on from the state its rows hold must find them written for this instance in the frame
            // before: counted when not. Then the stamp of this frame, which the passes that read the guide check.
            if (!reset && state.guideState != HAIR_GUIDE_STAMP(instanceIndex, sim.frameNumber - 1u))
            {
                InterlockedAdd(metrics[instanceIndex * HAIR_SIM_METRIC_COUNT + HAIR_SIM_METRIC_STALE_GUIDES], 1u);
            }
            state.guideState = HAIR_GUIDE_STAMP(instanceIndex, sim.frameNumber);
        }
        if (reset)
        {
            state.position = state.rigid + keptOffset;
            state.solverPrevious = state.position;
            state.previousPosition = state.previousRigid + keptOffset;
            state.solverSeconds = 0.0f;
        }
        else
        {
            state.previousPosition = state.position;
            if (pointIndex == 0u)
            {
                rootShift = state.position - state.previousRigid;
                rootMove = state.rigid - state.position;
            }
            else if (pointIndex > 1u)
            {
                if (state.solverSeconds > 0.0f)
                {
                    fastest = max(fastest, distance(state.position, state.solverPrevious) / state.solverSeconds);
                }
                if (!advance)
                {
                    state.position += rootMove;
                    state.solverPrevious += rootMove;
                }
            }
        }
        guidePoints[base + pointIndex] = state;
    }

    // The colliders follow the attach bone when the instance has one, and the entity.
    float4x4 colliderTransform = object.model;
    float4x4 previousColliderTransform = object.prevModel;
    if (instance.skinningInstanceSlot != HAIR_INVALID_INDEX && instance.attachBone != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<SkinningInstanceGPUInfo> infos =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
        StructuredBuffer<HairSkinMatrix> bones =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
        const SkinningInstanceGPUInfo info = infos[instance.skinningInstanceSlot];
        if (instance.attachBone < info.boneCount)
        {
            colliderTransform = mul(bones[info.transformOffsetMatrices + instance.attachBone], object.model);
            previousColliderTransform = mul(bones[info.previousTransformOffsetMatrices + instance.attachBone], object.prevModel);
        }
    }
    const uint colliderCount = min(instance.colliderCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    // The body the instance's `body` colliders follow (hair.colliders body_entity): another entity's transform, with its
    // previous one as the frame before bound it (Hair.SimPrevious), and no root shift (that is the head's). Without one
    // they follow the instance's.
    float4x4 bodyTransform = colliderTransform;
    float4x4 previousBodyTransform = previousColliderTransform;
    float3 bodyShift = rootShift;
    float bodyScale = scale;
    if (instance.bodyObjectIndex != HAIR_INVALID_INDEX)
    {
        const PerObjectBuffer bodyObject = HairSimPreviousModel(perObject[instance.bodyObjectIndex], simPrevious[instance.bodyPreviousRow]);
        bodyTransform = bodyObject.model;
        previousBodyTransform = bodyObject.prevModel;
        bodyShift = float3(0.0f, 0.0f, 0.0f);
        bodyScale = HairModelScale(bodyObject.model);
    }
    HairColliderFrame colliderFrames[2];
    colliderFrames[HAIR_COLLIDER_FRAME_ENTITY] = HairMakeColliderFrame(colliderTransform, previousColliderTransform, rootShift);
    colliderFrames[HAIR_COLLIDER_FRAME_BODY] = HairMakeColliderFrame(bodyTransform, previousBodyTransform, bodyShift);
    HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE];
    // How far any collider goes over the frame: the furthest either end of its axis does (the capsule is the set of
    // points within its radius of the axis, so no part of it goes further). The substeps below keep that under
    // HAIR_SIM_SUBSTEP_TRAVEL each.
    float colliderTravel = 0.0f;
    uint colliderIndex;
    for (colliderIndex = 0u; colliderIndex < HAIR_MAX_COLLIDERS_PER_INSTANCE; ++colliderIndex)
    {
        HairColliderMotion motion = (HairColliderMotion)0;
        if (colliderIndex < colliderCount)
        {
            const HairColliderGPU collider = colliders[instance.colliderBase + colliderIndex];
            const bool body = collider.frame == HAIR_COLLIDER_FRAME_BODY;
            const float4x4 transform = body ? bodyTransform : colliderTransform;
            const float4x4 previousTransform = body ? previousBodyTransform : previousColliderTransform;
            const float3 shift = body ? bodyShift : rootShift;
            motion.a0 = mul(float4(collider.a, 1.0f), previousTransform).xyz + shift;
            motion.b0 = mul(float4(collider.b, 1.0f), previousTransform).xyz + shift;
            motion.a1 = mul(float4(collider.a, 1.0f), transform).xyz;
            motion.b1 = mul(float4(collider.b, 1.0f), transform).xyz;
            motion.radius = collider.radius * (body ? bodyScale : scale);
            motion.frame = body ? HAIR_COLLIDER_FRAME_BODY : HAIR_COLLIDER_FRAME_ENTITY;
            colliderTravel = max(colliderTravel, max(distance(motion.a0, motion.a1), distance(motion.b0, motion.b1)));
        }
        motions[colliderIndex] = motion;
    }

    // The rod solver's frames: last frame's become the previous ones; a guide that starts, or is promoted, takes frames
    // parallel transported along where its points are.
    RWStructuredBuffer<float4> guideFrames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES];
    StructuredBuffer<HairGuideRodRest> rodRests = ResourceDescriptorHeap[HAIR_GUIDE_ROD_REST];
    const HairQuat rootRotation = HairRodRootRotation(follow);
    const HairQuat previousRootRotation = HairRodRootRotation(previousFollow);
    if (framed && pointCount >= 3u)
    {
        if (reset || promoted)
        {
            HairRodResetFrames(guidePoints, guideFrames, points, cluster, restBase, base, pointCount, rootRotation, follow.basis[2], 0u);
            HairRodResetFrames(guidePoints, guideFrames, points, cluster, restBase, base, pointCount, previousRootRotation, follow.basis[2], 1u);
        }
        else
        {
            for (pointIndex = 0u; pointIndex + 1u < pointCount; ++pointIndex)
            {
                guideFrames[2u * (base + pointIndex) + 1u] = guideFrames[2u * (base + pointIndex)];
            }
        }
    }

    // When time passes there are enough substeps for how far the root goes, how far the guide's fastest point would and
    // how far the colliders go. Otherwise one substep of no length puts the kinematic points on the root and takes the
    // rest out of the colliders, which have turned with the entity where the points only moved with the root.
    const uint askedSubsteps = advance ? sim.stepCount * max(sim.substeps, 1u) : 1u;
    const float travel = advance ? max(max(length(rootMove), fastest * sim.stepSeconds * (float)sim.stepCount), colliderTravel) : 0.0f;
    const uint substepCount = reset || pointCount < 3u ? 0u
        : clamp((uint)ceil(travel / HAIR_SIM_SUBSTEP_TRAVEL), askedSubsteps, max(askedSubsteps, HAIR_SIM_MAX_SUBSTEPS));
    const float substepSeconds = advance && substepCount != 0u
        ? sim.stepSeconds * (float)sim.stepCount / (float)substepCount
        : sim.stepSeconds / (float)max(sim.substeps, 1u);
    // The rod solver's drag is its groom's (GroomPhysicalMaterial::drag); the current solver's hair.sim's.
    const float drag = framed ? instance.drag : sim.damping;
    const float dragShare = 1.0f - exp(-drag * substepSeconds);
    const float3 gravityStep = sim.gravity * (substepSeconds * substepSeconds);
    const float stretchCompliance = sim.stretchCompliance / (substepSeconds * substepSeconds);
    const float bendCompliance = sim.bendCompliance / (substepSeconds * substepSeconds);
    // The rod solver's: how far its rest state moves rest offsets and lengths (both scale with gravity), drag along the
    // strand at half the rate across it (a thin cylinder's, by slender-body theory), the share of the root's motion
    // each substep hands the points directly, and its material.
    const float forceScale = length(sim.gravity) / 9.81f;
    const float alongDragShare = 1.0f - exp(-0.5f * drag * substepSeconds);
    const float carried = substepCount != 0u ? (1.0f - saturate(sim.inertiaScale)) / (float)substepCount : 0.0f;
    RWStructuredBuffer<float4> simScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH];
    const uint restRow = instance.guideRestBase + range.offset;
    HairRodParameters rodParameters;
    rodParameters.bendCompliance = sim.rodBendCompliance > 0.0f ? sim.rodBendCompliance : instance.rodBendCompliance;
    rodParameters.twistRatio = max(instance.rodTwistRatio, 1.0e-3f);
    rodParameters.inverseStepSquared = 1.0f / (substepSeconds * substepSeconds);
    rodParameters.substepSeconds = substepSeconds;
    rodParameters.forceScale = (sim.testFlags & HAIR_SIM_TEST_PLAIN_REST) != 0u ? 0.0f : forceScale; // 0: no sag-free rest state
    rodParameters.scale = scale;
    rodParameters.margin = sim.collisionMargin;
    rodParameters.staticFriction = instance.staticFriction;
    rodParameters.exactBend = (sim.testFlags & HAIR_SIM_TEST_EXACT_BEND) != 0u ? 1.0f : 0.0f;
    rodParameters.admit = (sim.testFlags & HAIR_SIM_TEST_ADMIT) != 0u ? 1.0f : 0.0f;
    rodParameters.fold = (sim.testFlags & HAIR_SIM_TEST_FOLD) != 0u ? 1.0f : 0.0f;
    // Static friction in the solve as well as after it: hair.sim rod_stick, off by default (HAIR_SIM_TEST_NO_STICK set: step S1's
    // friction after the solve only; docs/hair.md, "Body contact (S3)").
    const bool stick = (sim.testFlags & HAIR_SIM_TEST_NO_STICK) == 0u;
    // The trace's meta rows (step S4c; HAIR_SIM_TRACE_META in HairRuntimeGPUTypes.h): what a CPU replay needs to rebuild the
    // guide without its groom, as the trace starts.
    if (tracing && rod && traceCursor == 0u && substepCount != 0u)
    {
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META, float4(rodParameters.bendCompliance, rodParameters.twistRatio, rodParameters.forceScale, scale));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 1u, float4(sim.collisionMargin, instance.staticFriction, instance.kineticFriction, drag));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 2u, float4(sim.shapeCompliance, asfloat(sim.testFlags), sim.maxSpeed, sim.inertiaScale));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 3u, float4(sim.gravity, substepSeconds));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 4u, float4(rootRotation.v, rootRotation.w));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 5u, float4(follow.basis[2], asfloat(colliderCount)));
        for (colliderIndex = 0u; colliderIndex < HAIR_MAX_COLLIDERS_PER_INSTANCE; ++colliderIndex)
        {
            const uint row = HAIR_SIM_TRACE_META + HAIR_SIM_TRACE_META_COLLIDERS + 2u * colliderIndex;
            HairTraceStore(simTrace, row, float4(motions[colliderIndex].a1, motions[colliderIndex].radius));
            HairTraceStore(simTrace, row + 1u, float4(motions[colliderIndex].b1, asfloat(motions[colliderIndex].frame)));
        }
        for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
        {
            const uint row = HAIR_SIM_TRACE_META + HAIR_SIM_TRACE_META_POINTS + 3u * pointIndex;
            const HairGuideRodRest rest = rodRests[restRow + pointIndex];
            HairTraceStore(simTrace, row, float4(HairDecodePointPosition(cluster, points[restBase + pointIndex]), rest.stiffness));
            HairTraceStore(simTrace, row + 1u, float4(rest.bend, rest.tension));
            HairTraceStore(simTrace, row + 2u, float4(guidePoints[base + pointIndex].rigid, rest.twist));
        }
        simTrace[7] = HAIR_SIM_TRACE_HEADER_ROWS;
    }
    // The cosserat solver's: k~_bt (EI over rho A) from the bend compliance at 1 cm, its rest state for this frame, and
    // a velocity history that starts empty with the guide.
    const float cosseratBend = 1.0e-8f / max(rodParameters.bendCompliance, 1.0e-20f);
    if (cosserat && pointCount >= 3u && substepCount != 0u)
    {
        HairCosseratPrepareRest(simScratch, points, cluster, restBase, base, pointCount, scale, forceScale, cosseratBend, sim.cosseratStretchRatio,
            (sim.cosseratFlags & HAIR_COSSERAT_FLAG_SAG_FREE) != 0u, follow.basis[2]);
    }
    if (cosserat && (reset || promoted))
    {
        for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
        {
            simScratch[HairCosseratSlot(base + pointIndex, HAIR_COSSERAT_SCRATCH_VELOCITY)] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
    }
    uint clampedPoints = 0u;
    // Points a collider passed through (hair.sim count_tunnels), counted where it would happen: the rod solver's first
    // projection of a substep, which takes the colliders from their last substep's pose to this one's.
    const bool countTunnels = (sim.testFlags & HAIR_SIM_TEST_COUNT_TUNNELS) != 0u && advance;
    uint tunnels = 0u;
    uint contactReleases = 0u;
    uint contactResolves = 0u;
    uint contactAdmissions = 0u;
    float solvePenetration = 0.0f; // deepest a point ended a substep's last solve inside a collider (the first projection after it)
    uint twistIterations = 0u;
    float twistResidual = 0.0f;
    for (uint substep = 0u; substep < substepCount; ++substep)
    {
        const float frameShare = (float)(substep + 1u) / (float)substepCount;
        const float time = sim.time + (float)(substep + 1u) * substepSeconds;
        const uint traceRow = tracing && traceCursor < traceCapacity
            ? HAIR_SIM_TRACE_HEADER_ROWS + traceCursor * pointCount * HAIR_SIM_TRACE_POINT_ROWS : HAIR_INVALID_INDEX;

        // 1. The kinematic points.
        for (pointIndex = 0u; pointIndex < 2u; ++pointIndex)
        {
            HairGuidePoint state = guidePoints[base + pointIndex];
            state.solverPrevious = state.position;
            state.position = lerp(state.previousPosition, state.rigid, frameShare);
            guidePoints[base + pointIndex] = state;
        }

        // 2r. The rod solver's integration: drag toward the air from the velocity relative to it, across and along the
        //     strand; gravity; the velocity clamp relative to the root's motion; and inertia scaling, which moves each
        //     point by a share of its rigid pose's motion over the substep without giving it that velocity.
        if (framed && advance)
        {
            const float3 rootStep = guidePoints[base].position - guidePoints[base].solverPrevious;
            const float gravitySquared = dot(sim.gravity, sim.gravity);
            float3 parentPosition = guidePoints[base + 1u].position;
            const float limit = sim.maxSpeed * substepSeconds;
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                HairGuidePoint state = guidePoints[base + pointIndex];
                float3 step = state.solverSeconds > 0.0f
                    ? (state.position - state.solverPrevious) * (substepSeconds / state.solverSeconds)
                    : float3(0.0f, 0.0f, 0.0f);
                const float3 tangent = HairSafeNormalize(state.position - parentPosition, follow.basis[2]);
                const float3 relative = HairWind(sim, state.position, time) * substepSeconds - step;
                const float3 relativeAlong = tangent * dot(relative, tangent);
                step += (relative - relativeAlong) * dragShare + relativeAlong * alongDragShare;
                const float3 relativeStep = step - rootStep;
                const float relativeLength = length(relativeStep);
                if (sim.maxSpeed > 0.0f && relativeLength > limit)
                {
                    step = rootStep + relativeStep * (limit / relativeLength);
                    ++clampedPoints;
                }
                const float3 inertia = (state.rigid - state.previousRigid - rootShift) * carried;
                if (cosserat)
                {
                    // The sweeps start from the point's velocity and the share of gravity its own acceleration along gravity
                    // showed over the last substep (Chen et al. 2024's adaptive start, as the reference's startIterate): a point
                    // at rest on its supports starts at rest. The target y keeps all of gravity (HAIR_COSSERAT_SCRATCH_TARGET).
                    const uint slot = HairCosseratSlot(base + pointIndex, HAIR_COSSERAT_SCRATCH_VELOCITY);
                    const float3 velocity = step / substepSeconds;
                    const float share = gravitySquared > 0.0f
                        ? saturate(dot(velocity - simScratch[slot].xyz, sim.gravity) / (substepSeconds * gravitySquared)) : 1.0f;
                    simScratch[slot] = float4(velocity, 0.0f);
                    simScratch[HairCosseratSlot(base + pointIndex, HAIR_COSSERAT_SCRATCH_TARGET)] = float4(0.0f, 0.0f, 0.0f, share);
                }
                parentPosition = state.position;
                state.solverPrevious = state.position + inertia;
                state.solverSeconds = substepSeconds;
                state.position += step + gravityStep + inertia;
                guidePoints[base + pointIndex] = state;
            }
        }

        // 2. Integrate. A velocity is kept as the distance covered in a substep, of the length the point last took.
        for (pointIndex = 2u; pointIndex < pointCount && advance && !framed; ++pointIndex)
        {
            HairGuidePoint state = guidePoints[base + pointIndex];
            float3 step = state.solverSeconds > 0.0f
                ? (state.position - state.solverPrevious) * (substepSeconds / state.solverSeconds)
                : float3(0.0f, 0.0f, 0.0f);
            step += (HairWind(sim, state.position, time) * substepSeconds - step) * dragShare;
            state.solverPrevious = state.position;
            state.solverSeconds = substepSeconds;
            state.position += step + gravityStep;
            guidePoints[base + pointIndex] = state;
        }

        // 3. Shape: toward the rigid pose at this substep, with a compliance that grows from the root to the tip. The
        //    rod solver's is optional: with its compliance at 0 it has none.
        for (pointIndex = 2u; pointIndex < pointCount && advance && (!framed || sim.shapeCompliance > 0.0f); ++pointIndex)
        {
            const HairGuidePoint state = guidePoints[base + pointIndex];
            const float along = (float)pointIndex / (float)(pointCount - 1u);
            const float compliance = sim.shapeCompliance * along * along / (substepSeconds * substepSeconds);
            const float3 goal = lerp(state.previousRigid + rootShift, state.rigid, frameShare);
            guidePoints[base + pointIndex].position = state.position + (goal - state.position) / (1.0f + compliance);
        }

        if (traceRow != HAIR_INVALID_INDEX)
        {
            HairTracePositions(simTrace, guidePoints, base, pointCount, traceRow, 0u, substepSeconds);
        }

        // 4c. The cosserat solver: the target y is where the integration and the pull took each point; the sweeps start
        //     from the adaptive guess (y less the share of gravity's step the point's acceleration did not show).
        if (cosserat && advance)
        {
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                const uint slot = HairCosseratSlot(base + pointIndex, HAIR_COSSERAT_SCRATCH_TARGET);
                const float3 y = guidePoints[base + pointIndex].position;
                const float share = simScratch[slot].w;
                simScratch[slot] = float4(y, share);
                guidePoints[base + pointIndex].position = y - gravityStep * (1.0f - share);
            }
            const HairQuat cosseratRoot = HairQuatNlerp(previousRootRotation, rootRotation, frameShare);
            const bool fused = (sim.cosseratFlags & HAIR_COSSERAT_FLAG_FUSED) != 0u;
            for (uint iteration = 0u; iteration < sim.cosseratIterations; ++iteration)
            {
                if (fused)
                {
                    HairCosseratFusedSweep(guidePoints, simScratch, guideFrames, base, pointCount, rodParameters.inverseStepSquared, cosseratBend,
                        sim.cosseratStretchRatio, motions, colliderCount, frameShare, sim.collisionMargin, colliderFrames, substepCount, instance.staticFriction,
                        instance.kineticFriction, (iteration & 1u) != 0u, cosseratRoot);
                    continue;
                }
                HairCosseratPositions(guidePoints, simScratch, guideFrames, base, pointCount, rodParameters.inverseStepSquared, cosseratBend,
                    sim.cosseratStretchRatio, motions, colliderCount, frameShare, sim.collisionMargin, colliderFrames, substepCount, instance.staticFriction,
                    instance.kineticFriction, (iteration & 1u) != 0u);
                HairCosseratOrientations(guidePoints, simScratch, guideFrames, base, pointCount, cosseratBend, sim.cosseratStretchRatio, cosseratRoot,
                    follow.basis[2]);
            }
        }

        // 4r. The rod solver: the colliders projected (the points they hold are then in contact, and the solve does not
        //     let them into the surface; how far each was pushed out starts its normal reaction), with rod_stick a point
        //     in contact held by static friction on the collider's material point it lay on (its slide over the substep
        //     taken back; the solve then does not move it at all), the frames carried onto their segments, then bend,
        //     stretch and twist in one solve, taken again without the contacts it would pull on and with the held points
        //     that static friction cannot hold sliding.
        const HairQuat substepRoot = HairQuatNlerp(previousRootRotation, rootRotation, frameShare);
        if (rod && advance)
        {
            const float previousShare = (float)substep / (float)substepCount;
            HairRodReleased released;
            released.a = uint2(0u, 0u);
            released.b = uint2(0u, 0u);
            released.held = uint2(0u, 0u);
            released.slid = uint2(0u, 0u);
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                float3 position = guidePoints[base + pointIndex].position;
                const float3 integrated = position;
                float reaction = 0.0f;
                for (colliderIndex = 0u; colliderIndex < colliderCount; ++colliderIndex)
                {
                    const HairColliderMotion motion = motions[colliderIndex];
                    const float radius = motion.radius + sim.collisionMargin;
                    float3 nearest;
                    float parameter;
                    const float gap = HairCapsuleDistance(position, lerp(motion.a0, motion.a1, frameShare), lerp(motion.b0, motion.b1, frameShare),
                        radius, nearest, parameter);
                    if (countTunnels && HairTunnelled(guidePoints[base + pointIndex].solverPrevious, integrated, lerp(motion.a0, motion.a1, previousShare),
                        lerp(motion.b0, motion.b1, previousShare), lerp(motion.a0, motion.a1, frameShare), lerp(motion.b0, motion.b1, frameShare), motion.radius))
                    {
                        ++tunnels; // the projection below puts it out on the far side
                    }
                    if (gap < 0.0f)
                    {
                        position = nearest + HairSafeNormalize(position - nearest, float3(0.0f, 1.0f, 0.0f)) * radius;
                        reaction -= gap;
                    }
                }
                // Static friction in the solve (step S3): a point on a collider's surface starts held where the collider's
                // material point under it has taken it. What that took back is kept for when it slides after all.
                float4 held = float4(0.0f, 0.0f, 0.0f, 0.0f);
                for (colliderIndex = 0u; colliderIndex < colliderCount && stick && held.w == 0.0f; ++colliderIndex)
                {
                    const HairColliderMotion motion = motions[colliderIndex];
                    const float3 a = lerp(motion.a0, motion.a1, frameShare);
                    const float3 b = lerp(motion.b0, motion.b1, frameShare);
                    const float radius = motion.radius + sim.collisionMargin;
                    float3 nearest;
                    float parameter;
                    if (HairCapsuleDistance(position, a, b, radius, nearest, parameter) > HAIR_ROD_CONTACT_BAND)
                    {
                        continue;
                    }
                    const float3 normal = HairSafeNormalize(position - nearest, float3(0.0f, 1.0f, 0.0f));
                    const float3 relative = position - guidePoints[base + pointIndex].solverPrevious -
                        HairColliderSurfaceStep(colliderFrames[motion.frame], position, substepCount);
                    float3 moved = position - (relative - normal * dot(relative, normal));
                    HairCapsuleDistance(moved, a, b, radius, nearest, parameter); // back onto the surface it lay on
                    moved = nearest + HairSafeNormalize(moved - nearest, normal) * radius;
                    held = float4(moved - position, 1.0f);
                    position = moved;
                    released.held = HairRodSetBit(released.held, pointIndex);
                }
                // Written whether or not static friction holds anything: the row also keeps the substep's admitted contacts.
                simScratch[HAIR_ROD_SCRATCH_STRIDE * (base + pointIndex) + HAIR_ROD_SCRATCH_HELD] = held;
                guidePoints[base + pointIndex].position = position;
                guidePoints[base + pointIndex].guideBlend = reaction;
            }
            if (traceRow != HAIR_INVALID_INDEX)
            {
                HairTracePositions(simTrace, guidePoints, base, pointCount, traceRow, 1u, asfloat(sim.frameNumber));
            }
            HairRodCarryFrames(guidePoints, guideFrames, points, cluster, restBase, base, pointCount, substepRoot, follow.basis[2]);
            uint solves = 0u;
            uint substepAdmissions = 0u;
            for (uint solve = 0u; solve < HAIR_ROD_CONTACT_SOLVES; ++solve)
            {
                ++solves;
                const uint releases = HairRodSolve(guidePoints, simScratch, guideFrames, rodRests, points, cluster, restBase, base, restRow, pointCount,
                    follow, previousFollow, rodParameters, motions, colliderCount, frameShare, simTrace, traceRow, released,
                    solve + 1u == HAIR_ROD_CONTACT_SOLVES, substepAdmissions);
                if (releases == 0u)
                {
                    break;
                }
                contactReleases += releases;
                ++contactResolves;
                HairRodUndoSolve(guidePoints, simScratch, base, pointCount, released);
            }
            contactAdmissions += substepAdmissions;
            // The trace's contact row (step S4c): the last solve's reaction, the point's contact state, the solves and admissions.
            for (pointIndex = 0u; pointIndex < pointCount && traceRow != HAIR_INVALID_INDEX; ++pointIndex)
            {
                const uint slot = HAIR_ROD_SCRATCH_STRIDE * (base + pointIndex);
                const float4 heldRow = simScratch[slot + HAIR_ROD_SCRATCH_HELD];
                const uint state = pointIndex < 2u ? 0u
                    : (HairRodBit(released.held, pointIndex) ? 1u : 0u) | (HairRodBit(released.slid, pointIndex) ? 2u : 0u) | (heldRow.w < -0.5f ? 4u : 0u);
                HairTraceStore(simTrace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + 11u,
                    float4(pointIndex < 2u ? 0.0f : simScratch[slot + 4u].w, (float)state, (float)solves, (float)substepAdmissions));
            }
        }
        else if (traceRow != HAIR_INVALID_INDEX)
        {
            HairTracePositions(simTrace, guidePoints, base, pointCount, traceRow, 1u, asfloat(sim.frameNumber));
        }

        // 4. Bend, the parents first. C = x[i] - x[i-1] - offset, where the offset is the rest offset turned with the
        //    parent segment; its gradient is 1 at the point, -(1 + M) at the parent and M at the grandparent, M being
        //    how the offset turns when the parent segment does.
        HairGuidePoint grandparent = guidePoints[base];
        HairGuidePoint parent = guidePoints[base + 1u];
        for (pointIndex = 2u; pointIndex < pointCount && advance && !framed; ++pointIndex)
        {
            HairGuidePoint state = guidePoints[base + pointIndex];
            const float3 restDirection = HairSafeNormalize(parent.rigid - grandparent.rigid, follow.basis[2]);
            const float3 parentSegment = parent.position - grandparent.position;
            const float parentLength = max(length(parentSegment), 1.0e-9f);
            const float3 direction = HairSafeNormalize(parentSegment, restDirection);
            const float3 offset = HairRotateBetween(restDirection, direction, state.rigid - parent.rigid);
            // Points 0 and 1 are held on the root.
            const float parentWeight = pointIndex > 2u ? 1.0f : 0.0f;
            const float grandparentWeight = pointIndex > 3u ? 1.0f : 0.0f;
            const float turn = length(offset) / parentLength;
            const float3 multiplier = (parent.position + offset - state.position) /
                (1.0f + parentWeight * (1.0f + turn) * (1.0f + turn) + grandparentWeight * turn * turn + bendCompliance);
            const float3 turned = cross(cross(offset, multiplier), direction) / parentLength; // transpose(M) * multiplier
            state.position += multiplier;
            parent.position -= parentWeight * (multiplier + turned);
            grandparent.position += grandparentWeight * turned;
            guidePoints[base + pointIndex].position = state.position;
            guidePoints[base + pointIndex - 1u].position = parent.position;
            guidePoints[base + pointIndex - 2u].position = grandparent.position;
            grandparent = parent;
            parent = state;
        }

        if (traceRow != HAIR_INVALID_INDEX)
        {
            HairTracePositions(simTrace, guidePoints, base, pointCount, traceRow, 2u, (float)substep);
        }

        // 5 and 6. Collide and solve stretch, HAIR_STRETCH_PASSES times, then collide once more: the substep ends with
        // no point inside a collider. The current solver's last collision applies friction; the rod solver's first one
        // does, Coulomb's, bounded by the normal reaction the substep's contacts gave the point.
        const uint lastPass = cosserat ? sim.cosseratStretchPasses : HAIR_STRETCH_PASSES;
        for (uint pass = 0u; pass <= lastPass; ++pass)
        {
            for (pointIndex = 2u; pointIndex < pointCount && colliderCount != 0u; ++pointIndex)
            {
                HairGuidePoint state = guidePoints[base + pointIndex];
                bool moved = false;
                float3 contactNormal = float3(0.0f, 0.0f, 0.0f);
                uint contactFrame = HAIR_COLLIDER_FRAME_ENTITY; // the transform the contact's collider follows
                for (colliderIndex = 0u; colliderIndex < colliderCount; ++colliderIndex)
                {
                    const HairColliderMotion motion = motions[colliderIndex];
                    const float3 a = lerp(motion.a0, motion.a1, frameShare);
                    const float3 b = lerp(motion.b0, motion.b1, frameShare);
                    const float radius = motion.radius + sim.collisionMargin;
                    float3 nearest;
                    float parameter;
                    const float gap = HairCapsuleDistance(state.position, a, b, radius, nearest, parameter);
                    if (framed && gap <= HAIR_ROD_CONTACT_BAND && dot(contactNormal, contactNormal) == 0.0f)
                    {
                        contactNormal = HairSafeNormalize(state.position - nearest, float3(0.0f, 1.0f, 0.0f));
                        contactFrame = motion.frame;
                    }
                    if (gap >= 0.0f)
                    {
                        continue;
                    }
                    const float3 normal = HairSafeNormalize(state.position - nearest, float3(0.0f, 1.0f, 0.0f));
                    state.position = nearest + normal * radius;
                    moved = true;
                    if (rod)
                    {
                        // Every push out of a collider is part of the point's normal reaction this substep.
                        state.guideBlend -= gap;
                        if (pass == 0u)
                        {
                            solvePenetration = max(solvePenetration, -gap);
                        }
                        continue;
                    }
                    if (cosserat)
                    {
                        continue; // its friction is in its position sweeps
                    }
                    if (pass != lastPass || !advance)
                    {
                        continue;
                    }
                    // Friction: the point's motion along the collider's surface, relative to the collider's own this substep.
                    const float3 colliderStep = lerp(motion.a1 - motion.a0, motion.b1 - motion.b0, parameter) / (float)substepCount;
                    const float3 relative = state.position - state.solverPrevious - colliderStep;
                    const float outward = dot(relative, normal);
                    const float3 kept = (relative - normal * outward) * (1.0f - sim.friction) + normal * max(outward, 0.0f);
                    state.solverPrevious = state.position - kept - colliderStep;
                }
                if (framed && advance && dot(contactNormal, contactNormal) > 0.0f && ((rod && pass == 0u) || pass == lastPass))
                {
                    const float3 surfaceStep = HairColliderSurfaceStep(colliderFrames[contactFrame], state.position, substepCount);
                    const float3 relative = state.position - state.solverPrevious - surfaceStep;
                    if (rod && pass == 0u && state.guideBlend > 0.0f)
                    {
                        // Coulomb friction against the material point of the collider under the point, bounded by the
                        // normal reaction so far (the projections and the solve), before the stretch solves: they share
                        // what it moves with the point's neighbours.
                        state.position += HairRodFrictionMove(relative, contactNormal, state.guideBlend, instance.staticFriction, instance.kineticFriction);
                    }
                    if (pass == lastPass)
                    {
                        // No velocity into the surface is kept.
                        state.solverPrevious += contactNormal * min(dot(relative, contactNormal), 0.0f);
                    }
                    moved = true;
                }
                if (moved)
                {
                    guidePoints[base + pointIndex] = state;
                }
            }

            if (pass == lastPass)
            {
                break;
            }

            // Stretch. Constraint c joins points c and c + 1, for c = 1 .. n - 2 (segment 0 is kinematic):
            // C = |x[c+1] - x[c]| - rest, with unit gradient n[c] at the upper point and -n[c] at the lower. With unit
            // inverse masses (0 for point 1) the system for the multipliers has the diagonal w[c] + 1 + compliance and
            // the off-diagonals -dot(n[c-1], n[c]). Forward elimination keeps each row's pivot and right side in the
            // upper point's scratch; back substitution moves the points.
            float3 normalBefore = float3(0.0f, 0.0f, 0.0f);
            float pivotBefore = 1.0f;
            float solvedBefore = 0.0f;
            uint constraint;
            for (constraint = 1u; constraint + 1u < pointCount; ++constraint)
            {
                const HairGuidePoint lower = guidePoints[base + constraint];
                const HairGuidePoint upper = guidePoints[base + constraint + 1u];
                const float3 delta = upper.position - lower.position;
                const float3 restDelta = upper.rigid - lower.rigid;
                const float3 normal = HairSafeNormalize(delta, HairSafeNormalize(restDelta, follow.basis[2]));
                const float lowerWeight = constraint == 1u ? 0.0f : 1.0f;
                const float offDiagonal = -lowerWeight * dot(normalBefore, normal);
                const float pivot = lowerWeight + 1.0f + stretchCompliance - offDiagonal * offDiagonal / pivotBefore;
                const float solved = (length(restDelta) - length(delta) - offDiagonal * solvedBefore) / pivot;
                guidePoints[base + constraint + 1u].scratch0 = pivot;
                guidePoints[base + constraint + 1u].scratch1 = solved;
                normalBefore = normal;
                pivotBefore = pivot;
                solvedBefore = solved;
            }
            float3 normalAfter = float3(0.0f, 0.0f, 0.0f);
            float multiplierAfter = 0.0f;
            for (constraint = pointCount - 2u; constraint >= 1u; --constraint)
            {
                const HairGuidePoint lower = guidePoints[base + constraint];
                HairGuidePoint upper = guidePoints[base + constraint + 1u];
                const float3 normal = HairSafeNormalize(upper.position - lower.position,
                    HairSafeNormalize(upper.rigid - lower.rigid, follow.basis[2]));
                const float multiplier = upper.scratch1 + dot(normal, normalAfter) * multiplierAfter / upper.scratch0;
                upper.position += normal * multiplier - normalAfter * multiplierAfter;
                guidePoints[base + constraint + 1u].position = upper.position;
                normalAfter = normal;
                multiplierAfter = multiplier;
            }
            // The trace's rows after each stretch pass, with the normal reaction so far (step S4c).
            for (pointIndex = 0u; pointIndex < pointCount && rod && traceRow != HAIR_INVALID_INDEX; ++pointIndex)
            {
                HairTraceStore(simTrace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + 8u + min(pass, 2u),
                    float4(guidePoints[base + pointIndex].position, pointIndex >= 2u ? guidePoints[base + pointIndex].guideBlend : 0.0f));
            }
        }

        // 7r. The rod solver's frames, after the substep's moves: Newton steps of the twist energy over the frames' turns
        //     until none turns by more than HAIR_ROD_TWIST_TOLERANCE (torque equilibrium), at most HAIR_ROD_TWIST_ITERATIONS.
        if (rod)
        {
            // Gauss-Newton steps while the turns are large, exact ones once they are small (HairRodBendTwistLoad).
            float turned = 1.0f;
            for (uint iteration = 0u; iteration < HAIR_ROD_TWIST_ITERATIONS; ++iteration)
            {
                turned = HairRodUpdateFrames(guidePoints, guideFrames, rodRests, points, cluster, restBase, base, restRow, pointCount, substepRoot,
                    rodParameters, follow.basis[2], turned < HAIR_ROD_TWIST_EXACT_BELOW);
                ++twistIterations;
                if (turned <= HAIR_ROD_TWIST_TOLERANCE)
                {
                    break;
                }
            }
            twistResidual = max(twistResidual, turned);
        }

        // The trace's end-of-substep rows: position, gap, velocity's start, frame.
        if (traceRow != HAIR_INVALID_INDEX)
        {
            for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
            {
                const HairGuidePoint state = guidePoints[base + pointIndex];
                float gap = 1.0e6f;
                for (colliderIndex = 0u; colliderIndex < colliderCount; ++colliderIndex)
                {
                    const HairColliderMotion motion = motions[colliderIndex];
                    float3 nearest;
                    float parameter;
                    gap = min(gap, HairCapsuleDistance(state.position, lerp(motion.a0, motion.a1, frameShare), lerp(motion.b0, motion.b1, frameShare),
                        motion.radius + sim.collisionMargin, nearest, parameter));
                }
                const uint row = traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS;
                HairTraceStore(simTrace, row + 3u, float4(state.position, gap));
                HairTraceStore(simTrace, row + 4u, float4(state.solverPrevious, gap <= HAIR_ROD_CONTACT_BAND ? 1.0f : 0.0f));
                HairTraceStore(simTrace, row + 7u, framed && pointIndex + 1u < pointCount ? guideFrames[2u * (base + pointIndex)] : float4(0.0f, 0.0f, 0.0f, 0.0f));
                if (!rod)
                {
                    HairTraceStore(simTrace, row + 5u, float4(0.0f, 0.0f, 0.0f, 0.0f));
                    HairTraceStore(simTrace, row + 6u, float4(0.0f, 0.0f, 0.0f, 0.0f));
                }
            }
            ++traceCursor;
        }
    }
    if (tracing)
    {
        // The header: how far the trace has got, and full when the buffer is.
        simTrace[3] = pointCount;
        simTrace[4] = traceCursor;
        simTrace[6] = sim.frameNumber;
        if (traceCursor >= traceCapacity)
        {
            simTrace[0] = HAIR_SIM_TRACE_STATE_FULL;
        }
    }

    // What a substep of no length moved keeps its velocity.
    for (pointIndex = 2u; pointIndex < pointCount && substepCount != 0u && !advance; ++pointIndex)
    {
        const HairGuidePoint state = guidePoints[base + pointIndex];
        guidePoints[base + pointIndex].solverPrevious = state.solverPrevious + (state.position - state.previousPosition - rootMove);
    }

    // What the frame left, for the CPU: stretch, speed, distance from the rigid pose and clearance of the simulated
    // points (2 and up), and how far the frame moved them relative to the root.
    float stretchMax = 0.0f;
    float stretchSum = 0.0f;
    float speedMax = 0.0f;
    float speedSum = 0.0f;
    float deviationSum = 0.0f;
    float clearance = 1.0e6f;
    float motion = 0.0f;
    float compressionMax = 0.0f;
    // The guide's segments by strain, HAIR_SIM_METRIC_STRAIN_BINS bins of 8-bit counts four to a uint (a guide has at most
    // 65 points), added to the instance's histogram once per guide.
    uint strainBins[HAIR_SIM_METRIC_STRAIN_BINS / 4u];
    uint binIndex;
    for (binIndex = 0u; binIndex < HAIR_SIM_METRIC_STRAIN_BINS / 4u; ++binIndex)
    {
        strainBins[binIndex] = 0u;
    }
    const HairGuidePoint rootPoint = guidePoints[base];
    const float3 rootMotion = rootPoint.position - rootPoint.previousPosition;
    HairGuidePoint lowerPoint = guidePoints[base + min(1u, pointCount - 1u)];
    for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
    {
        const HairGuidePoint state = guidePoints[base + pointIndex];
        const float restLength = distance(state.rigid, lowerPoint.rigid);
        const float strain = restLength > 1.0e-9f ? distance(state.position, lowerPoint.position) / restLength - 1.0f : 0.0f;
        const float stretch = abs(strain);
        compressionMax = max(compressionMax, -strain);
        const uint bin = HAIR_SIM_METRIC_STRAIN_BIN(stretch);
        strainBins[bin >> 2u] += 1u << ((bin & 3u) * 8u);
        stretchMax = max(stretchMax, stretch);
        stretchSum += stretch;
        const float speed = state.solverSeconds > 0.0f ? distance(state.position, state.solverPrevious) / state.solverSeconds : 0.0f;
        speedMax = max(speedMax, speed);
        speedSum += speed;
        deviationSum += distance(state.position, state.rigid);
        motion = max(motion, HairGuidePointMotion(state, rootMotion));
        for (colliderIndex = 0u; colliderIndex < colliderCount; ++colliderIndex)
        {
            float3 nearest;
            float parameter;
            clearance = min(clearance, HairCapsuleDistance(state.position, motions[colliderIndex].a1, motions[colliderIndex].b1,
                motions[colliderIndex].radius, nearest, parameter));
        }
        lowerPoint = state;
    }
    const uint metricBase = instanceIndex * HAIR_SIM_METRIC_COUNT;
    const float simulatedPoints = (float)max(pointCount, 3u) - 2.0f;
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUIDES], 1u);
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_MAX], asuint(stretchMax));
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_COMPRESSION_MAX], asuint(compressionMax));
    for (binIndex = 0u; binIndex < HAIR_SIM_METRIC_STRAIN_BINS; ++binIndex)
    {
        const uint count = (strainBins[binIndex >> 2u] >> ((binIndex & 3u) * 8u)) & 0xFFu;
        if (count != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRAIN_HISTOGRAM + binIndex], count);
        }
    }
    // The trace's automatic pick: the first guide that ends a frame above the speed (or, HAIR_SIM_TRACE_MODE_STRAIN, with a
    // segment strained more than traceSpeed) takes the trace, from the next frame.
    const bool traceWanted = (sim.traceMode == HAIR_SIM_TRACE_MODE_AUTO && speedMax > sim.traceSpeed) ||
        (sim.traceMode == HAIR_SIM_TRACE_MODE_STRAIN && stretchMax > sim.traceSpeed);
    if (traceWanted && simTrace[0] == HAIR_SIM_TRACE_STATE_ARMED)
    {
        uint previousState;
        InterlockedCompareExchange(simTrace[0], HAIR_SIM_TRACE_STATE_ARMED, HAIR_SIM_TRACE_STATE_TRACING, previousState);
        if (previousState == HAIR_SIM_TRACE_STATE_ARMED)
        {
            simTrace[1] = instanceIndex;
            simTrace[2] = rank;
            simTrace[3] = pointCount;
            simTrace[4] = 0u;
            simTrace[5] = sim.frameNumber;
        }
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_SUM],
        (uint)min(stretchSum / simulatedPoints / HAIR_SIM_METRIC_STRETCH_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SPEED_MAX], asuint(speedMax));
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SPEED_SUM],
        (uint)min(speedSum / simulatedPoints / HAIR_SIM_METRIC_SPEED_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_DEVIATION_SUM],
        (uint)min(deviationSum / simulatedPoints / HAIR_SIM_METRIC_DEVIATION_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    if (colliderCount != 0u && pointCount > 2u)
    {
        const int units = (int)clamp(clearance / HAIR_SIM_METRIC_DISTANCE_UNIT, -2.0e9f, 2.0e9f);
        InterlockedMin(metrics[metricBase + HAIR_SIM_METRIC_COLLIDER_DISTANCE], (uint)units + HAIR_SIM_METRIC_DISTANCE_BIAS);
    }
    if (stretchMax > HAIR_SIM_METRIC_STRETCH_LIMIT)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCHED_GUIDES], 1u);
    }
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_ROOT_SHIFT], asuint(length(rootShift)));
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SUBSTEPS_MAX], substepCount);
    if (tunnels != 0u)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_TUNNELS], tunnels);
    }
    if (clampedPoints != 0u)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CLAMPED_POINTS], clampedPoints);
    }
    if (rod)
    {
        if (contactReleases != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_RELEASES], contactReleases);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_RESOLVES], contactResolves);
        }
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_TWIST_ITERATIONS], twistIterations);
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_TWIST_RESIDUAL], asuint(twistResidual));
        if (contactAdmissions != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_ADMISSIONS], contactAdmissions);
        }
        if (solvePenetration > 0.0f)
        {
            InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SOLVE_PENETRATION], asuint(solvePenetration));
        }
    }
    if (reset)
    {
        InterlockedAdd(metrics[metricBase + (keepShape ? HAIR_SIM_METRIC_RESUMED_GUIDES : HAIR_SIM_METRIC_RESET_GUIDES)], 1u);
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_LEVEL_GUIDES + min(binding.level, HAIR_MAX_GUIDE_LEVELS - 1u)], 1u);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SIMULATED_POINTS], pointCount);
    if (promoted)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_PROMOTED_GUIDES], 1u);
    }
    if ((guideState & (HAIR_GUIDE_STATE_PROMOTING | HAIR_GUIDE_STATE_DEMOTING)) != 0u)
    {
        // The guide-level pass pulls it toward its evaluated state yet, and measures its motion after that.
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_BLENDING_GUIDES], 1u);
    }
    else
    {
        InterlockedMax(metrics[metricBase + ((guideState & HAIR_GUIDE_STATE_CHANGED) != 0u
            ? HAIR_SIM_METRIC_TRANSITION_MOTION : HAIR_SIM_METRIC_STEADY_MOTION)], asuint(motion));
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairSimulateCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimulate(groupId, groupIndex, HAIR_SOLVER_CURRENT);
}

// HAIR_SOLVER_ROD's.
[shader("compute")]
[numthreads(64, 1, 1)]
void HairSimulateRodCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimulate(groupId, groupIndex, HAIR_SOLVER_ROD);
}

// HAIR_SOLVER_COSSERAT's.
[shader("compute")]
[numthreads(64, 1, 1)]
void HairSimulateCosseratCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimulate(groupId, groupIndex, HAIR_SOLVER_COSSERAT);
}
