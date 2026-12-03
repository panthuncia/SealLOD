// Guide simulation: one dispatch over every simulated instance (HairSimGroup: each thread group is 64 guides of one
// instance, and only the guide levels that can hold a simulated guide are covered), one thread per guide (a
// guide-capable strand, by rank), with a serial loop over the guide's points. The state is HairGuidePoint rows in world space, so root motion gives inertia.
// Step S11c: under the rod solver a thread first takes the rest test (HairRestGuide, hairSimulateShared.hlsli), which finishes
// the frame of a guide asleep that stays asleep without the solver's code below.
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
#define HAIR_COLLIDERS UintRootConstant9            // StructuredBuffer<HairColliderStateGPU>: the scene's colliders this frame (step S11d)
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
#define HAIR_GUIDE_DEBUG UintRootConstant20         // RWStructuredBuffer<float4>: the guide view's live metrics (step S4f); HAIR_INVALID_INDEX: off
#define HAIR_GUIDE_REST_POINTS UintRootConstant21   // StructuredBuffer<float4>: the guides' rest points (groom space), rows as Hair.GuideRodRest's (step S4f)
#define HAIR_SIM_GRID UintRootConstant22            // StructuredBuffer<uint>: the collective grid's cells, filled the frame before (step S5)
#define HAIR_GRID_STATE UintRootConstant23          // StructuredBuffer<HairGridStateGPU>, per instance row (step S5)
#define HAIR_GUIDE_CONSTRAINTS UintRootConstant24   // StructuredBuffer<HairGuideConstraint>, by guide (step S7)
#define HAIR_TIES UintRootConstant25                // StructuredBuffer<HairTie>, from HairInstanceGPU::tieBase (step S7)
#define HAIR_MESH_COLLIDERS UintRootConstant26      // StructuredBuffer<HairMeshColliderGPU> (step S8a)
#define HAIR_MESH_FIELDS UintRootConstant27         // StructuredBuffer<uint2>: the mesh colliders' fields
#define HAIR_MESH_SKINNED UintRootConstant28        // StructuredBuffer<float4>: their proxies as skinned
#define HAIR_MESH_TRIANGLES UintRootConstant29      // StructuredBuffer<HairMeshTriangleGPU>: their triangles
#define HAIR_WIND_FRAME UintRootConstant30          // StructuredBuffer<DynamicWindFrameGPU>: ProceduralWind's frame state; HAIR_INVALID_INDEX: not in the graph (stage 4 M0)
#define HAIR_GRID_AIR UintRootConstant31            // StructuredBuffer<float>: a grid cell's transmittance, Hair.GridAir (stage 4 M1)
#define HAIR_CONTACT_LOAD UintRootConstant32        // StructuredBuffer<int4>: two a contact row, Hair.ContactLoad (step S10b, hairContact.hlsl)
// Step S11c, hair.sim dispatch "inline" (the default): not 0: a guide asleep that stays asleep takes the rest path (HairRestGuide,
// hairSimulateShared.hlsli) and stops there; 0 ("ranks"): every guide takes this pass's frame, as before.
#ifdef HAIR_SIM_FAST_KERNEL
// Step S17h: the fast solver's dispatch also carries its lanes a guide (log2, bits 8-11; hairSimulateShared.hlsli's g_FastLanes):
// it has that many groups a HairSimGroup row, group g taking row g >> log2's part g & (lanes - 1).
#define HAIR_SIM_REST_INLINE (UintRootConstant34 & 0xFFu)
#define HAIR_SIM_FAST_LANES_LOG2 ((UintRootConstant34 >> 8u) & 15u)
#define HAIR_SIM_FAST_ROW (groupId.x >> HAIR_SIM_FAST_LANES_LOG2)
#define HAIR_SIM_FAST_PART (groupId.x & ((1u << HAIR_SIM_FAST_LANES_LOG2) - 1u))
#else
#define HAIR_SIM_REST_INLINE UintRootConstant34
#define HAIR_SIM_FAST_ROW groupId.x
#endif
#define HAIR_COLLIDER_LISTS UintRootConstant33       // StructuredBuffer<uint>: the instances' collider lists (step S11d, HAIR_COLLIDER_LIST_*)
#define HAIR_COVER_PINS UintRootConstant35           // RWStructuredBuffer<uint2>: the covers' pin masks, a guide's by rank (step S11e, hair.cover)
// Step S12d (hair.sim team_cooperative): the team kernel's parts with at most this many guides take the stretch passes, the frames' update
// and the banded solve cooperatively (hairSimulateTeam.hlsli); parts with more take them on each guide's thread.
// Its low 8 bits; bit 31 (hair.sim team_sort): the collision work's points are taken sorted by their expected cost (HairTeamSort).
// Step S15a, the split kernels (hairSimulateSplit.hlsli; compiled with HAIR_SIM_SPLIT): Hair.SplitThreads (uint or float, a guide's
// thread state field by field), Hair.SplitGroups (uint, the groups' records), the rows a thread-state field has (the last is the trash
// row of the threads past a group's 64 guides) and Hair.SplitThreads3 (float3, the state's two vectors).
#define HAIR_SPLIT_THREADS UintRootConstant37
#define HAIR_SPLIT_GROUPS UintRootConstant38
#define HAIR_SPLIT_ROWS UintRootConstant39
#define HAIR_SPLIT_THREADS3 UintRootConstant40
#define HAIR_SPLIT_TRASH (HAIR_SPLIT_ROWS - 1u)
#define HAIR_SPLIT_PARTS UintRootConstant41 // RWStructuredBuffer<uint> Hair.SplitRounds: the most parts a guide took, groups the Finish kernel took
#define HAIR_SPLIT_ARGS0 UintRootConstant42 // RWStructuredBuffer<uint> Hair.SplitArgs0 / 1: the even / odd rounds' dispatch arguments
#define HAIR_SPLIT_ARGS1 UintRootConstant43
#define HAIR_SPLIT_LISTS UintRootConstant44 // RWStructuredBuffer<uint> Hair.SplitLists: the rounds' groups by kind and parity
#define HAIR_SPLIT_ROUND UintRootConstant45 // the dispatch's round
#define HAIR_SPLIT_LIST_CAPACITY UintRootConstant46 // a list's entries (HairCapacities::splitGuides / 64)
#define HAIR_TEAM_CONTROL UintRootConstant36
#define HAIR_TEAM_COOPERATIVE (HAIR_TEAM_CONTROL & 255u)
// Bits 8-15 (hair.sim team_costly): a part whose sorted points are at least this percentage costly (near a collider) is cooperative too;
// 0: never.
#define HAIR_TEAM_COSTLY ((HAIR_TEAM_CONTROL >> 8u) & 255u)
#define HAIR_TEAM_SORTS ((HAIR_TEAM_CONTROL >> 31u) != 0u)
// Bits 16-17 (step S13b, hair.sim team_parallel): the stretch passes and the frames' update taken in one wave a guide, their tridiagonals
// by parallel cyclic reduction across its lanes, in every part (HairTeamCyclicSolve, hairSimulateTeam.hlsli).
#define HAIR_TEAM_PARALLEL_STRETCH (((HAIR_TEAM_CONTROL >> 16u) & 1u) != 0u)
#define HAIR_TEAM_PARALLEL_FRAMES (((HAIR_TEAM_CONTROL >> 17u) & 1u) != 0u)

// Stretch solves a substep. One leaves about 1e-3 of a segment's length on a calm strand, two 1e-5; the third is for
// roots and colliders that jump (a frame that repeats or skips the entity's motion).
#define HAIR_STRETCH_PASSES 3u

#include "HairShaders/hairRootFrame.hlsli"
#include "HairShaders/hairGrid.hlsli"

#include "HairShaders/hairMeshField.hlsli"
#include "HairShaders/hairDrag.hlsli"
#include "HairShaders/hairAir.hlsli"

typedef HairRootSkinMatrix HairSkinMatrix;

#include "HairShaders/hairSimulateShared.hlsli"

// How far the surface of a field collider moved under `x` over one substep, `substepDivisor` of which make the frame
// (the substep count; step S10a: a guarded part's fraction), through its mesh's own deformation (skinning; the entity's
// motion is the frame's HairColliderSurfaceStep), in the world. Zero for a capsule.
float3 HairColliderDeformStep(HairColliderMotion motion, float3 x, float frameShare, float substepDivisor)
{
    if (motion.kind != HAIR_COLLIDER_KIND_FIELD)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    StructuredBuffer<HairMeshColliderGPU> meshColliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const HairMeshColliderGPU field = meshColliders[motion.field];
    const HairRodPose pose = HairColliderFieldPose(motion, frameShare);
    const float4 rotation = float4(pose.rotation.v, pose.rotation.w);
    const float3 local = HairColliderRotate(float4(-rotation.xyz, rotation.w), x - pose.translation) / pose.scale;
    float3 gradient;
    uint cell;
    HairMeshFieldDistance(field, local, frameShare, gradient, cell);
    return HairColliderRotate(rotation, HairMeshSurfaceStep(field, local, cell, substepDivisor)) * pose.scale;
}

// Whether a substep's path from `start` to `end` crossed a field collider (step S8a's tunnelling guard): both ends outside
// (gap >= 0 at the end of the substep's field) but a point on the path inside the mesh itself (not only its margin: a point
// sliding over a convex surface cuts its chord a little into the margin), sampled at a quarter, a half and three
// quarters, where a thin feature (an ear's 5 mm against a 4 mm voxel) shows an inside no wider than the path's step; or the
// two ends on opposite sides of a sheet thinner than a voxel (the gradients at the ends opposed, both near the surface).
// `entry` gets the last sample outside before the first inside one (start when it is the ends' gradients), so the guard can
// put the point back on the side it came from.
bool HairFieldPathCrossed(HairColliderMotion motion, float3 start, float3 end, float frameShare, float extra, out float3 entry, out float3 entryNormal)
{
    entry = start;
    float3 surface;
    float parameter;
    float3 startNormal;
    float3 endNormal;
    const float startGap = HairColliderGap(motion, start, frameShare, extra, startNormal, surface, parameter);
    const float endGap = HairColliderGap(motion, end, frameShare, extra, endNormal, surface, parameter);
    entryNormal = startNormal;
    if (startGap < 0.0f || endGap < 0.0f || startGap >= HAIR_MESH_FAR || distance(start, end) < 1.0e-6f)
    {
        return false;
    }
    float3 previous = start;
    [unroll]
    for (uint k = 1u; k <= 3u; ++k)
    {
        const float3 sample = lerp(start, end, 0.25f * (float)k);
        float3 normal;
        if (HairColliderGap(motion, sample, frameShare, 0.0f, normal, surface, parameter) < 0.0f) // inside the mesh itself, not the margin
        {
            entry = previous;
            return true;
        }
        previous = sample;
    }
    // A sheet thinner than the field resolves: near the surface at both ends, facing opposite ways, and the path crossing
    // between them (it goes against the start's normal).
    StructuredBuffer<HairMeshColliderGPU> meshColliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const float near = extra + meshColliders[motion.field].voxel * HairColliderFieldPose(motion, frameShare).scale;
    return startGap < near && endGap < near && dot(startNormal, endNormal) < -0.5f && dot(end - start, startNormal) < 0.0f;
}


// The closest the segment p0 p1 comes to the segment a b (Ericson, "Real-Time Collision Detection", 5.1.9, clamped).
// Step S12b: HairSafeNormalize(v, HairSafeNormalize(rest, fallback)), the rest direction worked out only for a segment of no length
// (the same result; the stretch passes' normals otherwise read the rest pose for every segment).
float3 HairSafeNormalizeOrRest(float3 v, float3 rest, float3 fallback)
{
    const float lengthSquared = dot(v, v);
    [branch] if (lengthSquared > 1.0e-20f)
    {
        return v * rsqrt(lengthSquared);
    }
    return HairSafeNormalize(rest, fallback);
}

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

// Step S12c: the closest points of the segment p0 p1 and the segment a b as parameters, s along p0 p1 and t along a b
// (HairSegmentDistance's arithmetic).
void HairSegmentClosest(float3 p0, float3 p1, float3 a, float3 b, out float s, out float t)
{
    const float3 d1 = p1 - p0;
    const float3 d2 = b - a;
    const float3 r = p0 - a;
    const float aa = dot(d1, d1);
    const float ee = dot(d2, d2);
    const float ff = dot(d2, r);
    s = 0.0f;
    t = 0.0f;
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
}

// Step S12c (measurement, hair.sim count_tunnels): the deepest any of a guide's segments from point 1 on lies inside a capsule the
// guide's mask keeps (its radius less the distance from the segment to the axis), and the segments inside one by more than 0.1 mm.
float HairSegmentPenetration(RWStructuredBuffer<HairGuidePoint> guidePoints, uint base, uint pointCount, uint colliderMask, inout uint inside)
{
    float deepest = 0.0f;
    for (uint i = 2u; i < pointCount; ++i)
    {
        const float3 lower = guidePoints[base + i - 1u].position;
        const float3 upper = guidePoints[base + i].position;
        float worst = 0.0f;
        for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
        {
            const uint c = firstbitlow(pending);
            if (gs_HairColliders[c].kind == HAIR_COLLIDER_KIND_FIELD)
            {
                continue;
            }
            const HairColliderMotion motion = HairColliderOf(c);
            worst = max(worst, motion.radius - HairSegmentDistance(lower, upper, motion.a1, motion.b1));
        }
        inside += worst > 1.0e-4f ? 1u : 0u;
        deepest = max(deepest, worst);
    }
    return deepest;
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
#include "HairShaders/hairContact.hlsli"

// Step S12c (hair.sim rod_segment_contact, HAIR_SIM_TEST_SEGMENT_CONTACT; off by default; docs/hair.md, "Contacts and colliders"):
// only points collide, so a capsule thinner than a segment (a finger, a collar's edge, a brim) passes between two points. For each
// segment from point 1 on and each capsule the guide's mask keeps: the closest points of the segment and the capsule's axis; where the
// segment passes into the capsule while both its points are outside it, measured along the side it was on at the substep's start (so
// a capsule that went past its middle within the substep puts it back on that side, as a point's tunnelling test does), its two points
// move out along that side by the least-squares shares that take its closest point to the radius and the margin ((1 - s) and s of the
// way; point 1 and pinned points take none, and a contact within a quarter of a kinematic end is left).
// With `constrain` (before the solve) each free point it moved that has no admitted contact yet takes that side as a contact plane
// through where it now is (HAIR_ROD_FACE_ADMITTED, as a field's second face): the solve keeps it from moving back in and lets it go
// where it would pull away. Fields are not tested (S8b's position-level segment contact on the ear was worse and taken out). Returns
// the segments it moved.
uint HairRodSegmentContacts(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, uint base, uint pointCount,
    uint2 pins, uint colliderMask, float previousShare, float frameShare, float margin, bool constrain)
{
    uint moved = 0u;
    for (uint i = 2u; i < pointCount; ++i)
    {
        const uint j = i - 1u;
        const bool lowerFree = j >= 2u && !HairRodBit(pins, j);
        const bool upperFree = !HairRodBit(pins, i);
        if (!lowerFree && !upperFree)
        {
            continue;
        }
        float3 lower = guidePoints[base + j].position;
        float3 upper = guidePoints[base + i].position;
        const float3 lowerStart = guidePoints[base + j].solverPrevious;
        const float3 upperStart = guidePoints[base + i].solverPrevious;
        bool pushed = false;
        for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
        {
            const uint c = firstbitlow(pending);
            if (gs_HairColliders[c].kind == HAIR_COLLIDER_KIND_FIELD || HairColliderFar(c, 0.5f * (lower + upper), margin + 0.5f * distance(lower, upper)))
            {
                continue;
            }
            const HairColliderMotion motion = HairColliderOf(c);
            float3 a0;
            float3 b0;
            float3 a1;
            float3 b1;
            HairColliderEnds(motion, previousShare, a0, b0);
            HairColliderEnds(motion, frameShare, a1, b1);
            float s;
            float t;
            HairSegmentClosest(lower, upper, a1, b1, s, t);
            const float3 away = lerp(lower, upper, s) - lerp(a1, b1, t);
            float s0;
            float t0;
            HairSegmentClosest(lowerStart, upperStart, a0, b0, s0, t0);
            const float3 side = HairSafeNormalize(lerp(lowerStart, upperStart, s0) - lerp(a0, b0, t0), HairSafeNormalize(away, float3(0.0f, 1.0f, 0.0f)));
            // Only a segment through the capsule itself (not its margin: a chord over a large collider dips into the margin by its
            // sagitta), with both its points outside it (a point inside is the point contact's, or a root's), and not where only the
            // far end could take it out of a contact by a kinematic end (it would have to swing by depth / s).
            float endS;
            float endT;
            HairSegmentClosest(lower, lower, a1, b1, endS, endT);
            const bool lowerOut = distance(lower, lerp(a1, b1, endT)) > motion.radius;
            HairSegmentClosest(upper, upper, a1, b1, endS, endT);
            const bool upperOut = distance(upper, lerp(a1, b1, endT)) > motion.radius;
            const float lowerShare = lowerFree ? 1.0f - s : 0.0f;
            const float upperShare = upperFree ? s : 0.0f;
            const float norm = lowerShare * lowerShare + upperShare * upperShare;
            if (dot(away, side) >= motion.radius || !lowerOut || !upperOut || (!lowerFree && s < 0.25f) || (!upperFree && s > 0.75f) || norm < 1.0e-4f)
            {
                continue;
            }
            const float depth = motion.radius + margin - dot(away, side);
            lower += side * (lowerShare * depth / norm);
            upper += side * (upperShare * depth / norm);
            pushed = true;
            ++moved;
            for (uint end = 0u; end < 2u && constrain; ++end)
            {
                const uint row = base + (end == 0u ? j : i);
                if ((end == 0u ? lowerShare : upperShare) <= 0.0f || scratch[HairRodScratchSlot(row) + HAIR_ROD_SCRATCH_HELD].w != 0.0f)
                {
                    continue; // takes none, or is held by static friction or has its plane already
                }
                scratch[HairRodScratchSlot(row) + HAIR_ROD_SCRATCH_FACE] = float4(side, 0.0f);
                scratch[HairRodScratchSlot(row) + HAIR_ROD_SCRATCH_HELD] =
                    float4(0.0f, 0.0f, 0.0f, -(float)((HAIR_ROD_FACE_ADMITTED | (HAIR_ROD_NOT_ADMITTED << 8u)) + 1u));
            }
        }
        if (pushed)
        {
            if (lowerFree)
            {
                guidePoints[base + j].position = lower;
            }
            if (upperFree)
            {
                guidePoints[base + i].position = upper;
            }
        }
    }
    return moved;
}

// Step S10e (HAIR_ROD_GUARD_INSIDE in HairRodShared.h): whether the guarded part that just ended started with the guide's
// point 1 (its second kinematic point, held on the root frame) more than `depth` inside a collider's surface, from the start
// position HairRodGuardSave kept, against the colliders as the part leaves them. A shorter part does not fix that: point 2 is
// put out of the collider whatever the step, and point 1 pulls its segment long.
bool HairRodGuardStartedInside(RWStructuredBuffer<float4> scratch, uint base, uint colliderMask, float frameShare, float depth)
{
    const float3 start = scratch[HairRodScratchSlot(base + 1u) + HAIR_ROD_SCRATCH_GUARD].xyz;
    for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
    {
        float3 normal;
        float3 surface;
        float parameter;
        if (HairSlotGap(firstbitlow(pending), start, frameShare, 0.0f, normal, surface, parameter) < -depth)
        {
            return true;
        }
    }
    return false;
}

// Step S11a (HAIR_ROD_GUARD_SQUEEZE_* in HairRodShared.h): whether the guarded part that just ended started with any free point
// (from 2 on, not pinned) within `band` of two colliders whose normals there oppose, from the start positions HairRodGuardSave
// kept, against the colliders as the part leaves them: a point squeezed between them, which no shorter part frees.
bool HairRodGuardStartedSqueezed(RWStructuredBuffer<float4> scratch, uint base, uint pointCount, uint2 pins, uint colliderMask,
    float frameShare, float margin, float band)
{
    for (uint i = 2u; i < pointCount && countbits(colliderMask) >= 2u; ++i)
    {
        if (HairRodBit(pins, i))
        {
            continue;
        }
        const float3 start = scratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD].xyz;
        float3 first = float3(0.0f, 0.0f, 0.0f);
        for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
        {
            float3 normal;
            float3 surface;
            float parameter;
            if (HairSlotGap(firstbitlow(pending), start, frameShare, margin, normal, surface, parameter) > band)
            {
                continue;
            }
            if (dot(first, first) > 0.0f && HairRodGuardOpposed(first, normal))
            {
                return true;
            }
            first = dot(first, first) > 0.0f ? first : normal;
        }
    }
    return false;
}

// Step S11b's check (hair.sim broad_check): x against the colliders the guide's broad phase left out (`unmasked`, empty without
// the check), as the contact tests take it: the closest gap, and a miss for each it lies on or in.
void HairBroadCheck(uint unmasked, float3 x, float frameShare, float margin, inout uint misses, inout float closest)
{
    for (uint pending = unmasked; pending != 0u; pending &= pending - 1u)
    {
        float3 normal;
        float3 surface;
        float parameter;
        const float gap = HairSlotGap(firstbitlow(pending), x, frameShare, margin, normal, surface, parameter);
        closest = min(closest, gap);
        misses += gap <= HAIR_ROD_CONTACT_BAND ? 1u : 0u;
    }
}

// Step S12a (HAIR_ROD_GOAL_SWEEPS): the shape pull's goal put on the surface plus the margin of each of the guide's colliders it
// lies inside, again while one moved it (a crease of two). The CPU's GoalOutside.
float3 HairRodGoalOutside(float3 goal, uint colliderMask, float frameShare, float margin)
{
    for (uint sweep = 0u; sweep < HAIR_ROD_GOAL_SWEEPS && colliderMask != 0u; ++sweep)
    {
        bool moved = false;
        for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
        {
            float3 normal;
            float3 surface;
            float parameter;
            if (HairSlotGap(firstbitlow(pending), goal, frameShare, margin, normal, surface, parameter) < 0.0f)
            {
                goal = surface;
                moved = true;
            }
        }
        if (!moved)
        {
            break;
        }
    }
    return goal;
}

// Step S11a, covered guides (HAIR_ROD_COVER_BAND): where a point held on the root's frame (its frame-start position
// `start`, with its rigid pose's ends) is at the frame's end: its offset from its rigid pose carried by the head's pose.
float3 HairCoverEnd(HairGuidePoint state, float3 start, float3 rootShift, HairRodPose headStart, HairRodPose headEnd, bool headPosed)
{
    const float3 rigidStart = state.previousRigid + rootShift;
    return headPosed ? state.rigid + (HairRodPoseCarry(headStart, headEnd, start) - HairRodPoseCarry(headStart, headEnd, rigidStart))
                     : start + (state.rigid - rigidStart);
}

// Step S11e, a point a cover pins (docs/hair.md, "Covering hair (helmets, hats)"): where it is at the frame's end, from where it starts
// (state.previousPosition). Held: carried by the covering collider (coverStart to coverEnd; still when that did not move). Equip and
// release: carried by the head as a covered point is (HairCoverEnd: the helmet is still arriving or leaving, and the hair is the head's),
// then moved its share of the blend's rest of the way: into the cavity where the collider ends the frame (HairCoverSquash, in its mesh
// space), or to its rigid pose. Step S12c: in the release, while the covering collider is listed (`coverHere`), not past the shell: a
// point whose way back ends above the rim (or in the lip band under it, where the shell's edge is) outside the cavity (the shell still
// on, or not yet lifted off it) goes only as far as the cavity less the margin (HairCoverSquash); when the release ends it is free
// there, in contact with the shell from inside.
float3 HairCoverPinEnd(HairInstanceGPU instance, uint phase, HairGuidePoint state, HairRodPose coverStart, HairRodPose coverEnd, bool coverMoved,
    bool coverHere, float3 rootShift, HairRodPose headStart, HairRodPose headEnd, bool headPosed)
{
    if (phase == HAIR_COVER_HELD)
    {
        return coverMoved ? HairRodPoseCarry(coverStart, coverEnd, state.previousPosition) : state.previousPosition;
    }
    const float share = HairCoverStepShare(instance);
    const float3 carried = HairCoverEnd(state, state.previousPosition, rootShift, headStart, headEnd, headPosed);
    if (phase == HAIR_COVER_RELEASE)
    {
        const float3 released = carried + (state.rigid - carried) * share;
        if (!coverHere)
        {
            return released;
        }
        const float3 local = HairRodPoseLocal(coverEnd, released);
        return dot(local - instance.coverCenter, instance.coverAxis) > instance.coverRim - instance.coverShell
            ? HairRodPoseApply(coverEnd, HairCoverSquash(instance, local)) : released;
    }
    float3 local = HairRodPoseLocal(coverEnd, carried);
    local += (HairCoverSquash(instance, local) - local) * share;
    return HairRodPoseApply(coverEnd, local);
}

// Step S11b, the broad phase (docs/hair.md, "Colliders"): the colliders that could touch a guide this frame, a bit each of its
// group's list slots (step S11d), are the solid ones whose swept box (the collider pass's: both ends, or a field's box corners, at
// both poses, grown by the radius and by how far the pose path's turn takes them off the chord, HairBroadBulge; an own collider's
// grown by the guide's root shift) comes within the guide's box (its points' starts and rigid ends) grown by `grow` and the head
// turn's bulge, and then again by the travel of the colliders it took in (what they push it by). `travel`: the furthest a kept
// collider goes (0 for one that did not move; step S11a); `kept`: the OR of the kept colliders' flags.
uint HairBroadMask(uint solidMask, RWStructuredBuffer<HairGuidePoint> guidePoints, uint base, uint pointCount, float grow, HairRodPose headStart,
    HairRodPose headEnd, bool headPosed, out float travel, out uint kept)
{
    // The guide's box: where its points start and where their rigid pose ends; and the head turn's bulge at its farthest corner.
    float3 low = float3(1.0e30f, 1.0e30f, 1.0e30f);
    float3 high = -low;
    for (uint i = 0u; i < pointCount; ++i)
    {
        const HairGuidePoint state = guidePoints[base + i];
        low = min(low, min(state.position, state.rigid));
        high = max(high, max(state.position, state.rigid));
    }
    if (headPosed)
    {
        grow += HairBroadBulge(headStart.rotation, headEnd.rotation, length(max(abs(low - headEnd.translation), abs(high - headEnd.translation))));
    }
    const float shift = length(g_HairColliderShift);
    uint mask = 0u;
    travel = 0.0f;
    kept = 0u;
    for (uint pass = 0u; pass < 2u; ++pass)
    {
        mask = 0u;
        kept = 0u;
        float furthest = 0.0f;
        for (uint pending = solidMask; pending != 0u; pending &= pending - 1u)
        {
            const uint c = firstbitlow(pending);
            const uint flags = HairGroupColliderFlags(c);
            const float extra = (flags & HAIR_GROUP_COLLIDER_OWN) != 0u ? shift : 0.0f;
            if (HairBroadOverlap(low, high, grow + extra, gs_HairColliderLow[c].xyz, gs_HairColliderHigh[c].xyz))
            {
                mask |= 1u << c;
                kept |= flags;
                if ((flags & HAIR_COLLIDER_STATE_MOVED) != 0u || extra > 0.0f)
                {
                    furthest = max(furthest, gs_HairColliderLow[c].w + extra);
                }
            }
        }
        travel = furthest;
        grow += furthest;
    }
    return mask;
}

#include "HairShaders/hairCosserat.hlsli"

// Step S7: a guide's rig, as the simulate pass uses it (the rod and, since S17g, the fast solver; docs/hair.md, "Ties, bundles and braids (S7)").
struct HairRigGuide
{
    uint2 pins;        // pinned points (bit i - 2), none once their tie is released
    uint2 tiePoints;   // its points held by ties, the k-th by tie `tie + k`
    uint tie;          // its first tie, HAIR_INVALID_INDEX for none
    uint tieCount;
    bool sliding;      // its first tie is on the transform, sliding, not released: its tie point may move along the axis
    uint tiePoint;     // the first tie point
    float3 axis;       // the first tie's axis, groom space
    float staticFriction;
    float kineticFriction;
    float grip;        // m^2/s^2: the tie's grip over the linear density (HairTie::grip)
    uint clampFirst;   // the first tie's clamp: its tie point's run of pinned points, from 0 when it reaches the kinematic points
    uint clampLast;
    bool freeMember;   // a member of a free tie (the wave's ties)
    float radius;      // a bundle's rod: added to the collision margin
};

// The k-th set bit of a guide mask (bit i - 2 for point i): the point; HAIR_INVALID_INDEX past the last.
uint HairRigNthPoint(uint2 mask, uint k)
{
    for (uint i = 0u; i < k; ++i)
    {
        if (mask.x != 0u)
        {
            mask.x &= mask.x - 1u;
        }
        else
        {
            mask.y &= mask.y - 1u;
        }
    }
    return mask.x != 0u ? firstbitlow(mask.x) + 2u : mask.y != 0u ? firstbitlow(mask.y) + 34u : HAIR_INVALID_INDEX;
}

HairRigGuide HairLoadRigGuide(HairInstanceGPU instance, uint rank)
{
    HairRigGuide rig = (HairRigGuide)0;
    rig.tie = HAIR_INVALID_INDEX;
    rig.tiePoint = HAIR_INVALID_INDEX;
    rig.clampFirst = HAIR_INVALID_INDEX;
    if ((instance.simFlags & HAIR_SIM_FLAG_RIG) == 0u)
    {
        return rig;
    }
    StructuredBuffer<HairGuideConstraint> constraints = ResourceDescriptorHeap[HAIR_GUIDE_CONSTRAINTS];
    StructuredBuffer<HairTie> ties = ResourceDescriptorHeap[HAIR_TIES];
    const HairGuideConstraint c = constraints[instance.guideBase + rank];
    rig.tiePoints = uint2(c.tiePoints[0], c.tiePoints[1]);
    rig.tie = c.tie;
    rig.tieCount = countbits(rig.tiePoints.x) + countbits(rig.tiePoints.y);
    rig.radius = c.radius;
    const bool released = c.tie != HAIR_INVALID_INDEX && ((instance.tieReleased >> c.tie) & 1u) != 0u;
    rig.pins = released ? uint2(0u, 0u) : uint2(c.pins[0], c.pins[1]);
    if (c.tie != HAIR_INVALID_INDEX && !released)
    {
        const HairTie tie = ties[instance.tieBase + c.tie];
        rig.tiePoint = HairRigNthPoint(rig.tiePoints, 0u);
        rig.axis = tie.axis;
        rig.staticFriction = tie.staticFriction;
        rig.kineticFriction = tie.kineticFriction;
        rig.grip = tie.grip;
        rig.sliding = tie.attach == HAIR_TIE_ATTACH_TRANSFORM && tie.mode == HAIR_TIE_MODE_SLIDING && HairRodBit(rig.pins, rig.tiePoint);
        uint first = rig.tiePoint;
        while (first > 2u && HairRodBit(rig.pins, first - 1u))
        {
            --first;
        }
        rig.clampFirst = !HairRodBit(rig.pins, rig.tiePoint) ? HAIR_INVALID_INDEX : first == 2u && HairRodBit(rig.pins, 2u) ? 0u : first;
        rig.clampLast = rig.tiePoint;
    }
    for (uint k = 0u; k < rig.tieCount && c.tie != HAIR_INVALID_INDEX; ++k)
    {
        rig.freeMember = rig.freeMember ||
            (ties[instance.tieBase + c.tie + k].attach == HAIR_TIE_ATTACH_FREE && ((instance.tieReleased >> (c.tie + k)) & 1u) == 0u);
    }
    return rig;
}

// Step S7: the free ties among the guides of this wave (HAIR_TIE_ATTACH_FREE; the builder puts each free tie's members in one
// block of 32 ranks, so in one wave): each tie's members' points are kept within its radius (world) of their centroid,
// the corrections' mean taken off (the ring has no mass: no net impulse), in four Jacobi rounds. Every lane of the wave in
// the substep loop calls it; lanes with no free tie add nothing. pply false: measures only. Returns the largest distance
// past a radius it found (before its last round when it applies).
float HairProjectFreeTies(RWStructuredBuffer<HairGuidePoint> guidePoints, uint base, HairInstanceGPU instance, HairRigGuide rig, float scale, bool apply)
{
    StructuredBuffer<HairTie> ties = ResourceDescriptorHeap[HAIR_TIES];
    const uint lo = WaveActiveMin(rig.freeMember ? rig.tie : 0xFFFFFFFFu);
    const uint hi = WaveActiveMax(rig.freeMember ? rig.tie + rig.tieCount : 0u);
    float worst = 0.0f;
    for (uint t = lo; t < hi; ++t)
    {
        const HairTie tie = ties[instance.tieBase + t];
        const bool active = tie.attach == HAIR_TIE_ATTACH_FREE && ((instance.tieReleased >> t) & 1u) == 0u;
        const bool member = active && rig.freeMember && t >= rig.tie && t < rig.tie + rig.tieCount;
        const uint tieAt = member ? HairRigNthPoint(rig.tiePoints, t - rig.tie) : HAIR_INVALID_INDEX;
        const float count = (float)WaveActiveCountBits(member);
        if (count < 1.0f)
        {
            continue;
        }
        const float radius = tie.radius * scale;
        float3 p = member ? guidePoints[base + tieAt].position : float3(0.0f, 0.0f, 0.0f);
        for (uint jacobi = 0u; jacobi < 4u; ++jacobi)
        {
            const float3 centre = WaveActiveSum(member ? p : float3(0.0f, 0.0f, 0.0f)) / count;
            const float3 d = p - centre;
            const float l = length(d);
            const float3 move = member && l > radius ? d * (-(l - radius) / l) : float3(0.0f, 0.0f, 0.0f);
            if ((jacobi == 3u || !apply) && member)
            {
                worst = max(worst, l - radius);
            }
            if (!apply)
            {
                break;
            }
            const float3 mean = WaveActiveSum(move) / count;
            p += member ? move - mean : float3(0.0f, 0.0f, 0.0f);
        }
        if (member && apply)
        {
            guidePoints[base + tieAt].position = p;
        }
    }
    return worst;
}

// Step S7: a sliding tie's slide after a substep (step S17g: the fast solver's, after its length clamp; the rod's solve has it written out). The pull on
// its clamp along the ring's axis (the clamp's reaction, per unit mass over the substep) against the ring's grip, Coulomb's law in one
// dimension: past mu_s times the grip the point slides, by what is left after mu_k times it over the mass past the tie (step S4e's static
// and kinetic friction, along the strand); at most a segment either way.
float HairTieSlide(float slide, float3 clampReaction, float3 axis, HairRigGuide rig, StructuredBuffer<float4> guideRest, uint restBase, float scale,
    float substepSeconds, uint pointCount, bool giving)
{
    if (giving)
    {
        return HairTieGiveBack(slide, substepSeconds); // step S17i: released, the slide goes back
    }
    const float segment = distance(guideRest[restBase + rig.tiePoint + 1u].xyz, guideRest[restBase + rig.tiePoint].xyz) * scale;
    const float grip = rig.grip / max(segment, 1.0e-6f) * substepSeconds * substepSeconds;
    const float along = dot(clampReaction, axis);
    if (abs(along) > rig.staticFriction * grip)
    {
        // What is left moves the hair past the tie, its mass the guide's points past it (unit masses).
        const float tail = (float)max(pointCount - 1u - rig.tiePoint, 1u);
        slide = clamp(slide + sign(along) * (abs(along) - rig.kineticFriction * grip) / tail, -segment, segment);
    }
    return slide;
}

// Step S17d, the fast solver's length pass (follow the leader, Mueller et al. 2012; HairFastLeaderMove in HairRodShared.h): root to tip,
// each free point put back at its rest length from its parent along their segment (with `tolerance` above 0, only a segment off its
// rest length by more than that share, to the nearer bound), its parent's velocity taking HAIR_FAST_LEADER_DAMPING of the move back
// (its previous position moved by that much).
void HairFastLengthPass(RWStructuredBuffer<HairGuidePoint> guidePoints, uint base, uint pointCount, uint2 pins, float3 fallback, float tolerance)
{
    float3 parentPosition = guidePoints[base + 1u].position;
    float3 parentRigid = guidePoints[base + 1u].rigid;
    for (uint pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
    {
        float3 position = guidePoints[base + pointIndex].position;
        const float3 rigid = guidePoints[base + pointIndex].rigid;
        if (!HairRodBit(pins, pointIndex))
        {
            const float3 move = HairFastLeaderMove(position, parentPosition, rigid - parentRigid, fallback, tolerance);
            position += move;
            guidePoints[base + pointIndex].position = position;
            if (pointIndex > 2u && !HairRodBit(pins, pointIndex - 1u))
            {
                guidePoints[base + pointIndex - 1u].solverPrevious += HAIR_FAST_LEADER_DAMPING * move;
            }
        }
        parentPosition = position;
        parentRigid = rigid;
    }
}

// Step S17e, the fast solver's sag-free rest state (HairRod.h's SolveFastRest; HairFastCpu.h's FastRestOffset): point i's rest offset is
// its groomed one moved by its rest row (Hair.GuideRestPoints' second half, HairSimFrameGPU::fastRestRows: xyz its multipliers per unit
// build gravity in groom space, w its stiffness) times its bend compliance (without h^2) and gravity over the build gravity, at most
// HAIR_FAST_MAX_REST_SHIFT of the segment, turned into the world as the guide's root frame turns its rest points (HairFollowRoot).
float3 HairFastRestOffset(float3 rigidOffset, float3 multipliers, float bendCompliance, float forceScale, HairRootFollow follow)
{
    const float3 shift = HairFastRestShift(multipliers, bendCompliance, forceScale, length(rigidOffset), HAIR_FAST_MAX_REST_SHIFT);
    return rigidOffset + mul(mul(follow.restBasis, shift), follow.basis);
}

// The body of the solvers' entry points. `solver` (HAIR_SOLVER_*) is a literal in each, so each compiles to its own solver
// only: one shader holding both spent registers enough to halve the fast solver's speed.
void HairSimulate(uint3 groupId, uint groupIndex, uint solver)
{
#define HAIR_SIM_LEAVE return
#include "HairShaders/hairSimulateBegin.hlsli"
#undef HAIR_SIM_LEAVE
    for (uint substep = 0u; guarded ? tick < tickTotal : substep < substepCount; ++substep)
    {
        const uint tickEnd = tick + ticks;
        const float frameShare = guarded ? (float)tickEnd / (float)tickTotal : (float)(substep + 1u) / (float)substepCount;
        const bool lastSubstep = guarded ? tickEnd == tickTotal : substep + 1u == substepCount;
        // The share of the frame's collider and surface motion one substep takes is one over this.
        const float substepDivisor = guarded ? (float)tickTotal / (float)ticks : (float)max(substepCount, 1u);
        if (guarded)
        {
            substepSeconds = guardFrameSeconds * ((float)ticks / (float)tickTotal);
            dragShare = 1.0f - exp(-drag * substepSeconds);
            alongDragShare = 1.0f - exp(-0.5f * drag * substepSeconds);
            gravityStep = sim.gravity * (substepSeconds * substepSeconds);
            stretchCompliance = sim.stretchCompliance / (substepSeconds * substepSeconds);
            carried = (1.0f - saturate(sim.inertiaScale)) * ((float)ticks / (float)tickTotal);
            rodParameters.inverseStepSquared = 1.0f / (substepSeconds * substepSeconds);
            rodParameters.substepSeconds = substepSeconds;
            HairRodGuardSave(guidePoints, guideFrames, simScratch, base, pointCount);
            ++workSweeps;
            slideSaved = slide;
            airTakenSaved = airTakenSteps;
        }
        const float time = guarded ? sim.time + guardFrameSeconds * ((float)tickEnd / (float)tickTotal) : sim.time + (float)(substep + 1u) * substepSeconds;
        const uint traceRow = tracing && traceCursor < traceCapacity
            ? HAIR_SIM_TRACE_HEADER_ROWS + traceCursor * pointCount * HAIR_SIM_TRACE_POINT_ROWS : HAIR_INVALID_INDEX;

        // The substep's head pose (the pose path); every collider takes its own transform's where it is read (HairColliderEnds,
        // HairColliderFieldPose: the substep's frame share), and its material point's motion from the last substep's
        // (HairColliderSurfaceStep).
        const float previousFrameShare = guarded ? (float)tick / (float)tickTotal : (float)substep / (float)substepCount;
        const HairRodPose headPose = HairRodPoseLerp(headStart, headEnd, frameShare);

        // 1. The kinematic points: where the substep's pose takes them (on a frame that does not turn: the chord from where
        //    the last frame left them to this frame's root frame).
        for (pointIndex = 0u; pointIndex < 2u; ++pointIndex)
        {
            HairGuidePoint state = guidePoints[base + pointIndex];
            state.solverPrevious = state.position;
            // (The frame's last substep puts them on the root frame exactly, as the chord does.)
            state.position = headPosed ? (!lastSubstep
                                             ? HairRodPosePoint(headStart, headEnd, headPose, state.previousPosition, state.rigid, frameShare) : state.rigid)
                                       : lerp(state.previousPosition, state.rigid, frameShare);
            guidePoints[base + pointIndex] = state;
        }
        // Step S7: pinned points go with the substep's rigid pose as the shape pull's goal does (a sliding tie's point moved
        // along the ring's axis by its slide). The integration, the pull, the projections and the solve leave them there.
        for (pointIndex = 2u; pointIndex < pointCount && (rig.pins.x | rig.pins.y) != 0u; ++pointIndex)
        {
            if (!HairRodBit(rig.pins, pointIndex))
            {
                continue;
            }
            HairGuidePoint state = guidePoints[base + pointIndex];
            state.solverPrevious = state.position;
            if (HairRodBit(covered, pointIndex))
            {
                // Step S11a: a covered point keeps its offset from its rigid pose on the root's frame (still: exactly where it is).
                const float3 coverEnd = HairCoverEnd(state, state.previousPosition, rootShift, headStart, headEnd, headPosed);
                state.position = headPosed ? (!lastSubstep ? HairRodPosePoint(headStart, headEnd, headPose, state.previousPosition, coverEnd, frameShare) : coverEnd)
                                           : lerp(state.previousPosition, coverEnd, frameShare);
                state.solverSeconds = substepSeconds;
                guidePoints[base + pointIndex] = state;
                continue;
            }
            if (HairRodBit(coverPins, pointIndex))
            {
                // Step S11e: a point a cover pins, along its carrier's pose path (the covering collider's while held; the head's in the equip and the
                // release).
                const float3 pinEnd = HairCoverPinEnd(instance, coverPhase, state, coverStart, coverEnd, coverMoved, instance.coverSlot < colliderCount,
                    rootShift, headStart, headEnd, headPosed);
                if (lastSubstep)
                {
                    state.position = pinEnd;
                }
                else if (coverPhase != HAIR_COVER_HELD)
                {
                    state.position = headPosed ? HairRodPosePoint(headStart, headEnd, headPose, state.previousPosition, pinEnd, frameShare)
                                               : lerp(state.previousPosition, pinEnd, frameShare);
                }
                else if (coverPosed)
                {
                    state.position = HairRodPosePoint(coverStart, coverEnd, HairRodPoseLerp(coverStart, coverEnd, frameShare), state.previousPosition, pinEnd, frameShare);
                }
                else
                {
                    state.position = lerp(state.previousPosition, pinEnd, frameShare);
                }
                state.solverSeconds = substepSeconds;
                guidePoints[base + pointIndex] = state;
                continue;
            }
            state.position = (headPosed ? HairRodPosePoint(headStart, headEnd, headPose, state.previousRigid + rootShift, state.rigid, frameShare)
                                        : lerp(state.previousRigid + rootShift, state.rigid, frameShare)) +
                (rig.sliding && pointIndex == rig.tiePoint ? rigAxis * slide : float3(0.0f, 0.0f, 0.0f));
            state.solverSeconds = substepSeconds;
            guidePoints[base + pointIndex] = state;
        }

        // 2r. The rod solver's integration: drag toward the air from the velocity relative to it, across and along the
        //     strand; gravity; the velocity clamp relative to the root's motion; and inertia scaling, which moves each
        //     point by a share of its rigid pose's motion over the substep without giving it that velocity. Step S17f: the fast
        //     solver's too (with the physical drag, exposure, shielding and the local air field's rows where it has scratch rows).
        if ((framed || fast) && advance)
        {
            const float3 rootStep = guidePoints[base].position - guidePoints[base].solverPrevious;
            const float gravitySquared = dot(sim.gravity, sim.gravity);
            // Stage 4 M0: physical drag (hairDrag.hlsli) under gravity less buoyancy, or the old rate.
            const float3 buoyantGravity = sim.gravity * (1.0f - instance.dragBuoyancy);
            // The strand's direction at each point is taken where the substep starts: the parent as it was before it moved
            // (stage 4 M0: point 2 took the kinematic point 1 where this substep puts it, which tilted the drag's axes by the
            // substep's travel over a segment).
            float3 parentPosition = guidePoints[base + 1u].solverPrevious;
            const float limit = sim.maxSpeed * substepSeconds;
            for (pointIndex = 0u; pointIndex < 2u && traceRow != HAIR_INVALID_INDEX; ++pointIndex)
            {
                HairTraceStore(simTrace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + 12u, float4(0.0f, 0.0f, 0.0f, 0.0f));
                HairTraceStore(simTrace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + 13u, float4(0.0f, 0.0f, 0.0f, 0.0f));
            }
#ifdef HAIR_SIM_FAST_KERNEL
            // Step S17h: the guide's lanes take runs of consecutive points, each from its tip down, so that a point's parent is read
            // before it moves (its own lane's next point); the run's lowest point's parent (another lane's tip, a kinematic or a
            // pinned point) is read before any lane moves a point. The same arithmetic a point as root to tip.
            const uint runLength = (pointCount - 2u + g_FastLanes - 1u) / g_FastLanes;
            const uint runLow = min(2u + g_FastSub * runLength, pointCount);
            const uint runHigh = min(runLow + runLength, pointCount);
            const float3 runParent = runLow - 1u < 2u || HairRodBit(rig.pins, runLow - 1u) ? guidePoints[base + runLow - 1u].solverPrevious
                                                                                           : guidePoints[base + runLow - 1u].position;
            const uint clampedBefore = clampedPoints;
            const float airTakenBefore = airTakenSteps;
            for (uint runStep = runLow; runStep < runHigh; ++runStep)
            {
                pointIndex = runHigh - 1u - (runStep - runLow);
                parentPosition = pointIndex == runLow ? runParent
                    : HairRodBit(rig.pins, pointIndex - 1u) ? guidePoints[base + pointIndex - 1u].solverPrevious : guidePoints[base + pointIndex - 1u].position;
#else
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
#endif
                HairGuidePoint state = guidePoints[base + pointIndex];
                if (HairRodBit(rig.pins, pointIndex))
                {
                    parentPosition = state.solverPrevious; // a pinned point has moved already
                    if (traceRow != HAIR_INVALID_INDEX)
                    {
                        HairTraceStore(simTrace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + 12u, float4(0.0f, 0.0f, 0.0f, 0.0f));
                        HairTraceStore(simTrace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + 13u, float4(0.0f, 0.0f, 0.0f, 0.0f));
                    }
                    continue;
                }
                float3 step = state.solverSeconds > 0.0f
                    ? (state.position - state.solverPrevious) * (substepSeconds / state.solverSeconds)
                    : float3(0.0f, 0.0f, 0.0f);
                const float3 tangent = HairSafeNormalize(state.position - parentPosition, follow.basis[2]);
                float3 air = HairAirVelocity(sim, airSource, state.position, time, frameShare);
                const float3 stepBefore = step; // step S10a: for the trace's drag rows
                // Step S10a: the drag's exposure, the guide's (hair.medium exposure "groom") or the instance's.
                const float exposure = (sim.airFlags & HAIR_SIM_AIR_GUIDE_EXPOSURE) != 0u ? HairRodRestExposure(rodRests[restRow + pointIndex].mass) : instance.dragExposure;
                float traceRate = drag;
                if (physicalDrag)
                {
                    // Stage 4 M1: the air inside the groom (the frame's row: the hair's mean velocity and the transmittance), and
                    // with the drag in the solve's mass the point's inverse mass for this substep's solve, passes and pull.
                    const uint airSlot = HairRodScratchSlot(base + pointIndex) + HAIR_ROD_SCRATCH_AIR;
                    const float4 airRow = airRows ? simScratch[airSlot] : float4(0.0f, 0.0f, 0.0f, 0.0f);
                    if (shielded)
                    {
                        air = airRow.xyz + HairRodAirTransmittance(airRow) * (air - airRow.xyz);
                    }
                    // The move includes gravity's part (less buoyancy): not added again below.
                    float rateAcross;
                    if (porousAir && airRows)
                    {
                        // Stage 4 M3: the fibre array's drag at the fraction about the point, and the momentum it takes along the
                        // free relative flow (the drag's change of velocity: the move less the old one and gravity's part).
                        const float4 porous = simScratch[HairRodScratchSlot(base + pointIndex) + HAIR_ROD_SCRATCH_POROUS];
                        const float3 before = step;
                        step = HairDragRelaxedStepIn(step, air, tangent, buoyantGravity, instance, substepSeconds, HairDragArrayAcross(porous.x),
                            HairDragArrayAlong(porous.x), exposure, rateAcross);
                        airTakenSteps += guideRest[restBase + pointIndex].w * scale * sim.airDensity * sim.airKinematicViscosity /
                            max(instance.dragViscousRate, 1.0e-12f) * dot((step - before) / substepSeconds - buoyantGravity * substepSeconds, porous.yzw);
                    }
                    else
                    {
                        step = HairDragRelaxedStep(step, air, tangent, buoyantGravity, instance, substepSeconds, exposure, rateAcross);
                    }
                    if (airRows)
                    {
                        simScratch[airSlot] = HairRodPackAir(airRow.xyz, HairRodAirTransmittance(airRow),
                            g_HairDragInSolve ? HairDragSolveWeight(rateAcross, instance.dragAddedMass, substepSeconds) : 1.0f);
                    }
                    traceRate = rateAcross;
                }
                else
                {
                    const float3 relative = air * substepSeconds - step;
                    const float3 relativeAlong = tangent * dot(relative, tangent);
                    step += (relative - relativeAlong) * dragShare + relativeAlong * alongDragShare;
                }
                if (traceRow != HAIR_INVALID_INDEX)
                {
                    // Step S10a: the air the integration took and the drag's change of velocity (gravity's part taken out).
                    const float3 dragChange = (step - stepBefore) / substepSeconds - (physicalDrag ? buoyantGravity * substepSeconds : float3(0.0f, 0.0f, 0.0f));
                    HairTraceStore(simTrace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + 12u, float4(air, traceRate));
                    HairTraceStore(simTrace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + 13u, float4(dragChange, length(air - stepBefore / substepSeconds)));
                }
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
                state.position += step + (physicalDrag ? float3(0.0f, 0.0f, 0.0f) : gravityStep) + inertia;
                if (fast)
                {
                    state.guideBlend = 0.0f; // step S17d: the substep's normal reaction (the collisions' push-out) starts at 0
                }
                if (contacts)
                {
                    // Step S10b: the contacts' impulse over the frame, as an acceleration (the point's mass in the contacts' units).
                    StructuredBuffer<int4> contactLoad = ResourceDescriptorHeap[HAIR_CONTACT_LOAD];
                    const int4 impulse = contactLoad[2u * (contactRow + pointIndex)];
                    const float mass = max(guideRest[restBase + pointIndex].w * instance.contactMassScale, 1.0e-6f);
                    state.position += float3(impulse.xyz) * (HAIR_CONTACT_MOMENTUM_UNIT / (mass * contactSeconds)) * (substepSeconds * substepSeconds);
                }
                guidePoints[base + pointIndex] = state;
            }
#ifdef HAIR_SIM_FAST_KERNEL
            HAIR_SIM_LANE_SYNC();
            if (g_FastLanes > 1u)
            {
                clampedPoints = clampedBefore + HairLaneSumU(clampedPoints - clampedBefore);
                airTakenSteps = airTakenBefore + HairLaneSum(airTakenSteps - airTakenBefore);
            }
#endif
            workSweeps += 1u + (guarded && ticks > HAIR_ROD_GUARD_FORECAST_TICKS ? 1u : 0u); // the integration and the forecast
            // Step S10a, the guard's forecast: a free point whose move this part differs from its parent's by more than
            // HAIR_ROD_GUARD_FORECAST of their rest edge halves the part (taken back before anything else ran).
            if (guarded && ticks > HAIR_ROD_GUARD_FORECAST_TICKS && HairRodGuardMayHalve(guardSplits + guardRetries, guardFutile, askedSubsteps) &&
                HairRodGuardForecastSplits(guidePoints, simScratch, base, pointCount))
            {
                HairRodGuardRestore(guidePoints, guideFrames, simScratch, base, pointCount);
                ++workSweeps;
                airTakenSteps = airTakenSaved;
                ticks /= 2u;
                ++guardSplits;
                continue;
            }
        }

        // 3. Shape: toward the rigid pose at this substep, with a compliance that grows from the root to the tip. The
        //    rod solver's is optional: with its compliance at 0 it has none.
        for (pointIndex = 2u + HAIR_SIM_LANE_FIRST; pointIndex < pointCount && advance && (!framed || shapeCompliance > 0.0f); pointIndex += HAIR_SIM_LANE_STRIDE)
        {
            if (HairRodBit(rig.pins, pointIndex))
            {
                continue;
            }
            const HairGuidePoint state = guidePoints[base + pointIndex];
            const float along = (float)pointIndex / (float)(pointCount - 1u);
            float compliance = shapeCompliance * along * along / (substepSeconds * substepSeconds);
            if (g_HairDragInSolve)
            {
                compliance /= HairRodSolveWeight(simScratch, base + pointIndex); // stage 4 M1: the pull against the point's mass with its drag
            }
            float3 goal = headPosed ? HairRodPosePoint(headStart, headEnd, headPose, state.previousRigid + rootShift, state.rigid, frameShare)
                                    : lerp(state.previousRigid + rootShift, state.rigid, frameShare);
            if (rod && (sim.testFlags & HAIR_SIM_TEST_GOAL_OUTSIDE) != 0u)
            {
                goal = HairRodGoalOutside(goal, colliderMask, frameShare, collisionMargin); // step S12a: never a goal inside a collider
            }
            guidePoints[base + pointIndex].position = state.position + (goal - state.position) / (1.0f + compliance);
        }
        HAIR_SIM_LANE_SYNC(); // (step S17h)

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
                        sim.cosseratStretchRatio, colliderMask, frameShare, previousFrameShare, sim.collisionMargin, substepCount, staticFriction,
                        kineticFriction, (iteration & 1u) != 0u, cosseratRoot);
                    continue;
                }
                HairCosseratPositions(guidePoints, simScratch, guideFrames, base, pointCount, rodParameters.inverseStepSquared, cosseratBend,
                    sim.cosseratStretchRatio, colliderMask, frameShare, previousFrameShare, sim.collisionMargin, substepCount, staticFriction,
                    kineticFriction, (iteration & 1u) != 0u);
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
        workSweeps += rod && advance ? 3u : 0u; // the shape pull, the projection and the frames carried
        // The substep's contact state (held, slid, let go of), kept for the stretch passes (friction through the solve).
        HairRodReleased released;
        released.a = uint2(0u, 0u);
        released.b = uint2(0u, 0u);
        released.held = uint2(0u, 0u);
        released.slid = uint2(0u, 0u);
        if (rod && advance)
        {
            const float previousShare = previousFrameShare;
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                if (HairRodBit(rig.pins, pointIndex))
                {
                    // Step S7: a pin has no contact; its scratch row holds nothing.
                    simScratch[HairRodScratchSlot(base + pointIndex) + HAIR_ROD_SCRATCH_HELD] = float4(0.0f, 0.0f, 0.0f, 0.0f);
                    guidePoints[base + pointIndex].guideBlend = 0.0f;
                    continue;
                }
                float3 position = guidePoints[base + pointIndex].position;
                const float3 integrated = position;
                float reaction = 0.0f;
                HairBroadCheck(unmaskedColliders, position, frameShare, collisionMargin, broadMisses, broadClosest);
                for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
                {
                    colliderIndex = firstbitlow(pending);
                    // Step S12b: a capsule this far from the point does not push it (a field's path test below looks at the path).
                    if (!countTunnels && gs_HairColliders[colliderIndex].kind != HAIR_COLLIDER_KIND_FIELD && HairColliderFar(colliderIndex, position, collisionMargin))
                    {
                        continue;
                    }
                    const HairColliderMotion motion = HairColliderOf(colliderIndex);
                    if (motion.kind == HAIR_COLLIDER_KIND_FIELD)
                    {
                        // Step S8a's tunnelling guard for a field: a path through a thin feature (or a sheet thinner than the
                        // field resolves) puts the point back where it entered, on the side it came from, before the projection.
                        float3 entry;
                        float3 entryNormal;
                        if (HairFieldPathCrossed(motion, guidePoints[base + pointIndex].solverPrevious, position, frameShare, collisionMargin, entry, entryNormal))
                        {
                            position = entry;
                            tunnels += countTunnels ? 1u : 0u;
                        }
                    }
                    float3 normal;
                    float3 surface;
                    float parameter;
                    const float gap = HairColliderGap(motion, position, frameShare, collisionMargin, normal, surface, parameter);
                    if (motion.kind == HAIR_COLLIDER_KIND_CAPSULE && countTunnels)
                    {
                        float3 tunnelA;
                        float3 tunnelB;
                        float3 endA;
                        float3 endB;
                        HairColliderEnds(motion, previousShare, tunnelA, tunnelB);
                        HairColliderEnds(motion, frameShare, endA, endB);
                        if (HairTunnelled(guidePoints[base + pointIndex].solverPrevious, integrated, tunnelA, tunnelB, endA, endB, motion.radius))
                        {
                            ++tunnels; // the projection below puts it out on the far side
                        }
                    }
                    if (gap < 0.0f)
                    {
                        position = surface;
                        reaction -= gap;
                    }
                }
                // Static friction in the solve (step S3): a point on a collider's surface starts held where the collider's
                // material point under it has taken it. What that took back is kept for when it slides after all.
                float4 held = float4(0.0f, 0.0f, 0.0f, 0.0f);
                for (uint pending = colliderMask; pending != 0u && stick && held.w == 0.0f; pending &= pending - 1u)
                {
                    const HairColliderMotion motion = HairColliderOf(firstbitlow(pending));
                    float3 normal;
                    float3 surface;
                    float parameter;
                    if (HairColliderGap(motion, position, frameShare, collisionMargin, normal, surface, parameter) > HAIR_ROD_CONTACT_BAND)
                    {
                        continue;
                    }
                    const float3 relative = position - guidePoints[base + pointIndex].solverPrevious -
                        HairColliderSurfaceStep(motion, position, previousFrameShare, frameShare, substepDivisor) -
                        HairColliderDeformStep(motion, position, frameShare, substepDivisor);
                    float3 moved = position - (relative - normal * dot(relative, normal));
                    float3 movedNormal;
                    HairColliderGap(motion, moved, frameShare, collisionMargin, movedNormal, surface, parameter); // back onto the surface it lay on
                    moved = surface;
                    held = float4(moved - position, 1.0f);
                    released.held = HairRodSetBit(released.held, pointIndex);
                    // Friction through the solve (step S4e): a point whose slide over the substep is outside the cone of the
                    // projection's normal impulse is not held: it slides from the first solve, kinetic friction against its
                    // slide as the solve's impulse (the held move kept, marked given back: where friction would stop it).
                    const float holdLength = length(held.xyz);
                    if (frictionSolve && holdLength > staticFriction * reaction)
                    {
                        released.slid = HairRodSetBit(released.slid, pointIndex);
                        simScratch[HairRodScratchSlot(base + pointIndex) + HAIR_ROD_SCRATCH_FRICTION] =
                            float4(held.xyz * min(1.0f, kineticFriction * reaction / holdLength), reaction);
                        held.w = 2.0f;
                        continue;
                    }
                    position = moved;
                }
                // Written whether or not static friction holds anything: the row also keeps the substep's admitted contacts.
                simScratch[HairRodScratchSlot(base + pointIndex) + HAIR_ROD_SCRATCH_HELD] = held;
                guidePoints[base + pointIndex].position = position;
                guidePoints[base + pointIndex].guideBlend = reaction;
            }
            if (segmentContact)
            {
                // Step S12c: segments a capsule came into, pushed out, their points held off it in the solve.
                segmentContacts += HairRodSegmentContacts(guidePoints, simScratch, base, pointCount, rig.pins, colliderMask, previousShare, frameShare,
                    collisionMargin, true);
                ++workSweeps;
            }
            if (traceRow != HAIR_INVALID_INDEX)
            {
                HairTracePositions(simTrace, guidePoints, base, pointCount, traceRow, 1u, asfloat(sim.frameNumber));
            }
            HairRodCarryFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, substepRoot, follow.basis[2]);
            uint solves = 0u;
            uint substepAdmissions = 0u;
            for (uint solve = 0u; solve < HAIR_ROD_CONTACT_SOLVES; ++solve)
            {
                ++solves;
                const uint releases = HairRodSolve(guidePoints, simScratch, guideFrames, rodRests, guideRest, restBase, base, restRow, pointCount,
                    follow, previousFollow, rodParameters, colliderMask, frameShare, simTrace, traceRow, released,
                    solve + 1u == HAIR_ROD_CONTACT_SOLVES, substepAdmissions, frictionOvershoots, rig.pins, rig.clampFirst, rig.clampLast, clampReaction, false);
                ++workSolves;
                workSweeps += 2u;
                if (releases == 0u)
                {
                    break;
                }
                contactReleases += releases;
                ++contactResolves;
                HairRodUndoSolve(guidePoints, simScratch, base, pointCount, released, frictionSolve);
                ++workSweeps;
            }
            contactAdmissions += substepAdmissions;
            // Step S7: a sliding tie, from the solve's reaction on its clamp (HairTieSlide's arithmetic, written out: the call reordered this
            // kernel's phis).
            if (rig.sliding && advance && rig.tiePoint + 1u < pointCount)
            {
                const float segment = distance(guideRest[restBase + rig.tiePoint + 1u].xyz, guideRest[restBase + rig.tiePoint].xyz) * scale;
                const float grip = rig.grip / max(segment, 1.0e-6f) * substepSeconds * substepSeconds;
                const float along = dot(clampReaction, rigAxis);
                if (tieGiving)
                {
                    slide = HairTieGiveBack(slide, substepSeconds); // step S17i: released, the slide goes back
                }
                else if (abs(along) > rig.staticFriction * grip)
                {
                    const float tail = (float)max(pointCount - 1u - rig.tiePoint, 1u);
                    slide = clamp(slide + sign(along) * (abs(along) - rig.kineticFriction * grip) / tail, -segment, segment);
                }
            }
            frictionSlides += frictionSolve ? countbits(released.slid.x & released.held.x) + countbits(released.slid.y & released.held.y) : 0u;
            // The trace's contact row (step S4c): the last solve's reaction, the point's contact state, the solves and admissions.
            for (pointIndex = 0u; pointIndex < pointCount && traceRow != HAIR_INVALID_INDEX; ++pointIndex)
            {
                const uint slot = HairRodScratchSlot(base + pointIndex);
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

        // 4. Bend (HairFastBend in HairRodShared.h: C = x[i] - x[i-1] - offset, the rest offset turned with the parent segment).
        //    Step S17c: the compliance is the groom's (GroomPhysicalMaterial, as the rod's bend rows take it: HairRodBendComplianceOf's
        //    rest chord and material length scaling, over the point's stiffness row), and pinned points are kinematic (inverse mass 0).
        //    A locked tie's clamp takes the pushes on its points (clampReaction, for the tie's load).
        //    Step S17d2: solved exactly, once a substep (HairFastFactor: the chain's block Cholesky root to tip, back substitution
        //    tip to root; multipliers from zero), at HAIR_FAST_BEND_FACTOR (1) times that compliance: the rod's static deflection and
        //    frequency at any resolution. The factors go in the instance's lent Hair.SimScratch rows (four of a point's: C1 = R(i, i-1) and
        //    Q_i = R_i^-1, lower triangular; step S17h: substitutions in Cholesky form) and the forward solution in the point's scratch0, scratch1
        //    and guideBlend (free until the collisions: it is restored to 0); C2 = R(i+2, i) = w_i M_{i+2} Q_i^T is not stored, M is worked out
        //    again in the back sweep from the points it has not
        //    moved yet. An instance without scratch rows (the scratch did not go round) takes S17d's symmetric Gauss-Seidel sweep, root to
        //    tip then tip to root, at HAIR_FAST_SWEEP_FACTOR (2: two sweeps that keep no multipliers apply a compliance twice), stiff only
        //    where one sweep resolves a joint. Carries are plain vectors (DXC's struct read-ahead trap).
        const bool fastClamp = fast && rig.clampFirst != HAIR_INVALID_INDEX;
        if (fast)
        {
            clampReaction = float3(0.0f, 0.0f, 0.0f); // the last substep's (the end of the frame reads it)
        }
        // Step S17e: the sag-free rest state's rows (stiffness and multipliers), or (hair.sim fast_sag_free false) the rod's rows' stiffness and none.
        // (Step S17f: declared in each branch; declared before them they changed the rod kernels' code, unused there.)
        if (advance && !framed && instance.simScratchBase != HAIR_INVALID_INDEX)
        {
            const bool fastPlain = (sim.testFlags & HAIR_SIM_TEST_FAST_PLAIN_REST) != 0u;
            const float fastForceScale = fastPlain ? 0.0f : length(sim.gravity) / 9.81f;
            const uint fastRestRow = sim.fastRestRows + restRow;
            // Root to tip: rows, factors, the forward solution. Carried: the grandparent (a) and the parent (b) of the point, rows
            // i-1's and i-2's R^-1 (q1, q2), row i-1's C1 (c1) and turn (t), the forward solutions of rows i-1 and i-2 (y1, y2).
            float3 aPosition = guidePoints[base].position;
            float3 aRigid = guidePoints[base].rigid;
            float3 bPosition = guidePoints[base + 1u].position;
            float3 bRigid = guidePoints[base + 1u].rigid;
            float3 q1r0 = float3(1.0f, 0.0f, 0.0f), q1r1 = float3(0.0f, 1.0f, 0.0f), q1r2 = float3(0.0f, 0.0f, 1.0f);
            float3 q2r0 = q1r0, q2r1 = q1r1, q2r2 = q1r2;
            float3 c1r0 = float3(0.0f, 0.0f, 0.0f), c1r1 = c1r0, c1r2 = c1r0;
            float3 tr0 = c1r0, tr1 = c1r0, tr2 = c1r0;
            float3 y1 = c1r0, y2 = c1r0;
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                const float3 position = guidePoints[base + pointIndex].position;
                const float3 rigid = guidePoints[base + pointIndex].rigid;
                const float selfWeight = HairRodBit(rig.pins, pointIndex) ? 0.0f : 1.0f;
                const float parentWeight = pointIndex > 2u && !HairRodBit(rig.pins, pointIndex - 1u) ? 1.0f : 0.0f;
                const float grandparentWeight = pointIndex > 3u && !HairRodBit(rig.pins, pointIndex - 2u) ? 1.0f : 0.0f;
                const float4 fastRest = guideRest[fastRestRow + pointIndex];
                const float stiffness = fastPlain ? rodRests[restRow + pointIndex].stiffness : fastRest.w;
                const float bendCompliance = HAIR_FAST_BEND_FACTOR * HairRodBendComplianceOf(rodParameters.bendCompliance, length(rigid - bRigid),
                    rodParameters.materialLength) / (stiffness > 0.0f ? stiffness : 1.0f);
                const float compliance = bendCompliance * rodParameters.inverseStepSquared;
                const float3 restOffset = HairFastRestOffset(rigid - bRigid, fastRest.xyz, bendCompliance, fastForceScale, follow);
                const HairFastBendRowState row = HairFastBendRow(position, bPosition, aPosition, HairSafeNormalize(bRigid - aRigid, follow.basis[2]), restOffset);
                const HairFastMat3 turn = HairFastTurnMatrix(row.d, row.o, row.sOverL, row.invL);
                const HairFastFactorRow factor = HairFastFactor(turn, HairFastMat(tr0, tr1, tr2), selfWeight, parentWeight, grandparentWeight, compliance,
                    HairFastMat(q1r0, q1r1, q1r2), HairFastMat(q2r0, q2r1, q2r2), HairFastMat(c1r0, c1r1, c1r2));
                const float3 y = HairFastLowerVec(factor.q, (selfWeight + parentWeight + grandparentWeight > 0.0f ? -row.c : float3(0.0f, 0.0f, 0.0f)) -
                    HairFastMatVec(factor.c1, y1) - HairFastMatVec(factor.c2, y2));
                const float3 z = y;
                const uint slot = HairRodScratchSlot(base + pointIndex);
                simScratch[slot + 0u] = float4(factor.c1.r0, factor.q.r0.x);
                simScratch[slot + 1u] = float4(factor.c1.r1, factor.q.r1.y);
                simScratch[slot + 2u] = float4(factor.c1.r2, factor.q.r2.z);
                simScratch[slot + 3u] = float4(factor.q.r1.x, factor.q.r2.x, factor.q.r2.y, 0.0f);
                guidePoints[base + pointIndex].scratch0 = z.x;
                guidePoints[base + pointIndex].scratch1 = z.y;
                guidePoints[base + pointIndex].guideBlend = z.z;
                q2r0 = q1r0;
                q2r1 = q1r1;
                q2r2 = q1r2;
                q1r0 = factor.q.r0;
                q1r1 = factor.q.r1;
                q1r2 = factor.q.r2;
                c1r0 = factor.c1.r0;
                c1r1 = factor.c1.r1;
                c1r2 = factor.c1.r2;
                tr0 = turn.r0;
                tr1 = turn.r1;
                tr2 = turn.r2;
                y2 = y1;
                y1 = y;
                aPosition = bPosition;
                aRigid = bRigid;
                bPosition = position;
                bRigid = rigid;
            }
            // Tip to root: lambda_i = Q_i^T (u_i - C1_{i+1}^T lambda_{i+1} - w_i Q_i M_{i+2}^T lambda_{i+2}); point i moves by w_i (lambda_i -
            // (I + M_{i+1})^T lambda_{i+1} + M_{i+2}^T lambda_{i+2}). Carried: lambda of rows i+1 and i+2, row i+1's C1 = R(i+1, i), row i+2's turn
            // (d, o, s/l, 1/l), point i+1's rigid pose, and the weights of points i+1 and i+2. M_{i+1} is worked out from points i and i-1
            // before point i moves. Down to point 1 for a clamp's push on the kinematic points (point 0 after the loop).
            float3 lambda1 = float3(0.0f, 0.0f, 0.0f), lambda2 = lambda1;
            float3 l1r0 = lambda1, l1r1 = lambda1, l1r2 = lambda1;
            float3 farD = lambda1, farO = lambda1;
            float farS = 0.0f, farInverse = 0.0f;
            float3 nextOffset = lambda1; // row i+1's rest offset (step S17e: with its sag-free move)
            float nextWeight = 0.0f, farWeight = 0.0f;
            for (pointIndex = pointCount - 1u; pointIndex >= 1u; --pointIndex)
            {
                float3 position = guidePoints[base + pointIndex].position;
                const float3 rigid = guidePoints[base + pointIndex].rigid;
                const float3 parentPosition = guidePoints[base + pointIndex - 1u].position;
                const float3 parentRigid = guidePoints[base + pointIndex - 1u].rigid;
                // Row i+1's turn: its parent segment runs from point i-1 to point i.
                const HairFastBendRowState nearRow = HairFastBendRow(position, position, parentPosition, HairSafeNormalize(rigid - parentRigid, follow.basis[2]),
                    nextOffset);
                const float3 nearTurned = pointIndex + 1u < pointCount ? HairFastTurnTVec(nearRow.d, nearRow.o, nearRow.sOverL, nearRow.invL, lambda1) : float3(0.0f, 0.0f, 0.0f);
                const float3 farTurned = HairFastTurnTVec(farD, farO, farS, farInverse, lambda2);
                const float selfWeight = pointIndex >= 2u && !HairRodBit(rig.pins, pointIndex) ? 1.0f : 0.0f;
                float3 lambda = float3(0.0f, 0.0f, 0.0f);
                if (pointIndex >= 2u)
                {
                    const uint slot = HairRodScratchSlot(base + pointIndex);
                    const float4 s0 = simScratch[slot + 0u];
                    const float4 s1 = simScratch[slot + 1u];
                    const float4 s2 = simScratch[slot + 2u];
                    const float4 s3 = simScratch[slot + 3u];
                    const HairFastMat3 q = HairFastMat(float3(s0.w, 0.0f, 0.0f), float3(s3.x, s1.w, 0.0f), float3(s3.y, s3.z, s2.w));
                    const float3 z = float3(guidePoints[base + pointIndex].scratch0, guidePoints[base + pointIndex].scratch1, guidePoints[base + pointIndex].guideBlend);
                    // (A pinned point's row still has a multiplier: its parent and grandparent may be free.)
                    lambda = HairFastLowerTVec(q, z - HairFastMatTVec(HairFastMat(l1r0, l1r1, l1r2), lambda1) - HairFastLowerVec(q, farTurned) * selfWeight);
                    position += selfWeight * (lambda - lambda1 - nearTurned + farTurned);
                    guidePoints[base + pointIndex].position = position;
                    guidePoints[base + pointIndex].guideBlend = 0.0f;
                    l1r0 = s0.xyz;
                    l1r1 = s1.xyz;
                    l1r2 = s2.xyz;
                }
                if (fastClamp && pointIndex >= rig.clampFirst && pointIndex <= rig.clampLast)
                {
                    // The pushes of the rows of free points i+1 and i+2 on this clamp point (a clamp from 0 holds the kinematic points too).
                    clampReaction += nextWeight * (-lambda1 - nearTurned) + farWeight * farTurned;
                }
                lambda2 = lambda1;
                lambda1 = lambda;
                farD = nearRow.d;
                farO = nearRow.o;
                farS = nearRow.sOverL;
                farInverse = nearRow.invL;
                farWeight = nextWeight;
                nextWeight = selfWeight;
                if (pointIndex >= 2u)
                {
                    // This row's rest offset, as the root-to-tip sweep took it, for the row below's turn.
                    const float4 fastRest = guideRest[fastRestRow + pointIndex];
                    const float stiffness = fastPlain ? rodRests[restRow + pointIndex].stiffness : fastRest.w;
                    const float bendCompliance = HAIR_FAST_BEND_FACTOR * HairRodBendComplianceOf(rodParameters.bendCompliance, length(rigid - parentRigid),
                        rodParameters.materialLength) / (stiffness > 0.0f ? stiffness : 1.0f);
                    nextOffset = HairFastRestOffset(rigid - parentRigid, fastRest.xyz, bendCompliance, fastForceScale, follow);
                }
            }
            if (fastClamp && rig.clampFirst == 0u)
            {
                clampReaction += farWeight * HairFastTurnTVec(farD, farO, farS, farInverse, lambda2); // point 0: row 2's push
            }
        }
        else if (advance && !framed)
        {
            const bool fastPlain = (sim.testFlags & HAIR_SIM_TEST_FAST_PLAIN_REST) != 0u;
            const float fastForceScale = fastPlain ? 0.0f : length(sim.gravity) / 9.81f;
            const uint fastRestRow = sim.fastRestRows + restRow;
            // Carried: root to tip the grandparent (a) and the parent (b) of the next point; tip to root the next point (a) and its parent (b).
            float3 aPosition = guidePoints[base].position;
            float3 aRigid = guidePoints[base].rigid;
            float3 bPosition = guidePoints[base + 1u].position;
            float3 bRigid = guidePoints[base + 1u].rigid;
            for (uint sweep = 0u; sweep < 2u; ++sweep)
            {
                const bool back = sweep != 0u;
                for (uint k = 2u; k < pointCount; ++k)
                {
                    pointIndex = back ? pointCount + 1u - k : k;
                    const uint loaded = back ? pointIndex - 2u : pointIndex;
                    const float3 loadedPosition = guidePoints[base + loaded].position;
                    const float3 loadedRigid = guidePoints[base + loaded].rigid;
                    float3 position = back ? aPosition : loadedPosition;
                    const float3 rigid = back ? aRigid : loadedRigid;
                    float3 parentPosition = bPosition;
                    float3 grandPosition = back ? loadedPosition : aPosition;
                    const float3 grandRigid = back ? loadedRigid : aRigid;
                    // Points 0 and 1 are held on the root, pins where the substep put them.
                    const float selfWeight = HairRodBit(rig.pins, pointIndex) ? 0.0f : 1.0f;
                    const float parentWeight = pointIndex > 2u && !HairRodBit(rig.pins, pointIndex - 1u) ? 1.0f : 0.0f;
                    const float grandparentWeight = pointIndex > 3u && !HairRodBit(rig.pins, pointIndex - 2u) ? 1.0f : 0.0f;
                    const float4 fastRest = guideRest[fastRestRow + pointIndex];
                    const float stiffness = fastPlain ? rodRests[restRow + pointIndex].stiffness : fastRest.w;
                    const float bendCompliance = HAIR_FAST_SWEEP_FACTOR * HairRodBendComplianceOf(rodParameters.bendCompliance, length(rigid - bRigid),
                        rodParameters.materialLength) / (stiffness > 0.0f ? stiffness : 1.0f);
                    const float compliance = bendCompliance * rodParameters.inverseStepSquared;
                    const float3 restOffset = HairFastRestOffset(rigid - bRigid, fastRest.xyz, bendCompliance, fastForceScale, follow);
                    const HairFastBendStep step = HairFastBend(position, parentPosition, grandPosition, HairSafeNormalize(bRigid - grandRigid, follow.basis[2]),
                        restOffset, selfWeight, parentWeight, grandparentWeight, compliance, float3(0.0f, 0.0f, 0.0f));
                    if (fastClamp && selfWeight > 0.0f)
                    {
                        // (A clamp from 0 holds the kinematic points too.)
                        clampReaction -= pointIndex - 1u >= rig.clampFirst && pointIndex - 1u <= rig.clampLast ? step.multiplier + step.turned : float3(0.0f, 0.0f, 0.0f);
                        clampReaction += pointIndex - 2u >= rig.clampFirst && pointIndex - 2u <= rig.clampLast ? step.turned : float3(0.0f, 0.0f, 0.0f);
                    }
                    position += selfWeight * step.multiplier;
                    parentPosition -= parentWeight * (step.multiplier + step.turned);
                    grandPosition += grandparentWeight * step.turned;
                    // The point the window leaves is written: root to tip the grandparent, tip to root the point.
                    guidePoints[base + (back ? pointIndex : pointIndex - 2u)].position = back ? position : grandPosition;
                    aPosition = parentPosition;
                    aRigid = bRigid;
                    bPosition = back ? grandPosition : position;
                    bRigid = back ? grandRigid : rigid;
                }
                // Root to tip ends carrying the tip's parent (a) and the tip (b): the way back starts at the tip.
                const float3 swapPosition = aPosition;
                const float3 swapRigid = aRigid;
                aPosition = bPosition;
                aRigid = bRigid;
                bPosition = swapPosition;
                bRigid = swapRigid;
            }
            // (Tip to root ends at point 2: its parent and grandparent, kinematic, did not move.)
        }

        if (traceRow != HAIR_INVALID_INDEX)
        {
            HairTracePositions(simTrace, guidePoints, base, pointCount, traceRow, 2u, (float)substep);
        }

        // 5 and 6. Collide and solve stretch, HAIR_STRETCH_PASSES times (the fast solver HAIR_FAST_STRETCH_PASSES, then its length pass),
        // then collide once more: the substep ends with no point inside a collider (the fast solver's length clamp after it excepted).
        // Friction is Coulomb's, bounded by the normal reaction the substep's contacts gave the point (every push out of a collider; the
        // rod's solve's too), against the collider's material point: the rod's in the first collision, before the stretch passes, which
        // share what it moves with the neighbours; the fast solver's in the last (step S17d: in the first, a few guides of a groom on the
        // head never slept, 0.2-0.3 ms of Simulate at rest).
        uint lastPass = cosserat ? sim.cosseratStretchPasses : fast ? HAIR_FAST_STRETCH_PASSES : HAIR_STRETCH_PASSES;
        float guardWorst = 0.0f; // step S10a: the largest |strain| after the last stretch pass
        for (uint pass = 0u; pass <= lastPass; ++pass)
        {
            // Step S17d: the fast solver's length pass after its stretch passes, before the last collision (run after it, it pulled resting
            // points into the margin every substep: a 7-10 mm/s cycle that kept them awake). The last collision's push-outs are then
            // clamped (below).
            if (fast && advance && pass == lastPass)
            {
                HairFastLengthPass(guidePoints, base, pointCount, rig.pins, follow.basis[2], 0.0f);
                ++workSweeps;
            }
            for (pointIndex = 2u + HAIR_SIM_LANE_FIRST; pointIndex < pointCount && (colliderMask | unmaskedColliders) != 0u; pointIndex += HAIR_SIM_LANE_STRIDE)
            {
                if (HairRodBit(rig.pins, pointIndex))
                {
                    continue; // step S7: pins are not collided
                }
                HairGuidePoint state = guidePoints[base + pointIndex];
                bool moved = false;
                float3 contactNormal = float3(0.0f, 0.0f, 0.0f);
                uint contactCollider = 0u; // the collider of the contact (its frame, and a field's own deformation)
                HairBroadCheck(unmaskedColliders, state.position, frameShare, collisionMargin, broadMisses, broadClosest);
                for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
                {
                    colliderIndex = firstbitlow(pending);
                    if (HairColliderFar(colliderIndex, state.position, collisionMargin + HAIR_ROD_CONTACT_BAND))
                    {
                        continue; // step S12b: its gap is above the contact band (no contact, nothing to push out)
                    }
                    const HairColliderMotion motion = HairColliderOf(colliderIndex);
                    float3 normal;
                    float3 surface;
                    float parameter;
                    const float gap = HairColliderGap(motion, state.position, frameShare, collisionMargin, normal, surface, parameter);
                    if ((framed || fast) && gap <= HAIR_ROD_CONTACT_BAND && dot(contactNormal, contactNormal) == 0.0f)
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
                    if (rod || fast)
                    {
                        // Every push out of a collider is part of the point's normal reaction this substep.
                        state.guideBlend -= gap;
                        if (rod && pass == 0u)
                        {
                            solvePenetration = max(solvePenetration, -gap);
                        }
                    }
                    // (The cosserat solver's friction is in its position sweeps.)
                }
                if ((framed || fast) && advance && dot(contactNormal, contactNormal) > 0.0f && ((!cosserat && pass == 0u) || pass == lastPass))
                {
                    const HairColliderMotion contactMotion = HairColliderOf(contactCollider);
                    const float3 surfaceStep = HairColliderSurfaceStep(contactMotion, state.position, previousFrameShare, frameShare, substepDivisor) +
                        HairColliderDeformStep(contactMotion, state.position, frameShare, substepDivisor);
                    const float3 relative = state.position - state.solverPrevious - surfaceStep;
                    // (With friction through the solve a point the solve held or let slide has had its friction: step S4e.)
                    if (rod && pass == 0u && state.guideBlend > 0.0f && !(frictionSolve && HairRodBit(released.held, pointIndex) && !HairRodBit(released.a, pointIndex)))
                    {
                        // Coulomb friction against the material point of the collider under the point, bounded by the
                        // normal reaction so far (the projections and the solve), before the stretch solves: they share
                        // what it moves with the point's neighbours.
                        state.position += HairRodFrictionMove(relative, contactNormal, state.guideBlend, staticFriction, kineticFriction);
                    }
                    if (fast && pass == lastPass && state.guideBlend > 0.0f)
                    {
                        state.position += HairRodFrictionMove(relative, contactNormal, state.guideBlend, staticFriction, kineticFriction); // step S17d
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
            HAIR_SIM_LANE_SYNC(); // (step S17h)
            ++workSweeps; // the collision
            if (pass == lastPass)
            {
                if (segmentContact && advance && (sim.testFlags & HAIR_SIM_TEST_SEGMENT_CONTACT_POST) != 0u)
                {
                    // Step S12c: and the segments the passes took back into a capsule, out again (positions only).
                    segmentContacts += HairRodSegmentContacts(guidePoints, simScratch, base, pointCount, rig.pins, colliderMask, previousFrameShare,
                        frameShare, collisionMargin, false);
                    ++workSweeps;
                }
                break;
            }
            ++workPasses;
            workSweeps += 2u; // the stretch pass's elimination and back substitution
            // Step S7: the free ties, before each stretch pass (docs/hair.md, "Ties, bundles and braids (S7)": projected after the
            // last pass, containment was exact on the CPU but strain peaked at 16%; anchoring the tie points in the passes, 86%).
            // Step S17g: the fast solver's too (once more before its length pass: 7.5 -> 6.7 mm on the CPU, not taken).
            if (rod || fast)
            {
                HairProjectFreeTies(guidePoints, base, instance, rig, scale, true);
            }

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
                    if (fastClamp)
                    {
                        // Step S17c: the row's push on a locked tie's clamp from a free point past either end of it (the rod's solve
                        // measures its rows' push there: HairRodSolve's clampReaction).
                        const bool lowerHeld = constraint >= rig.clampFirst && constraint <= rig.clampLast;
                        const bool upperHeld = constraint + 1u >= rig.clampFirst && constraint + 1u <= rig.clampLast;
                        clampReaction += lowerHeld && !upperHeld ? -normal * multiplier : !lowerHeld && upperHeld ? normal * multiplier : float3(0.0f, 0.0f, 0.0f);
                    }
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
            // The trace's rows after each stretch pass, with the normal reaction so far (step S4c).
            for (pointIndex = 0u; pointIndex < pointCount && rod && traceRow != HAIR_INVALID_INDEX; ++pointIndex)
            {
                HairTraceStore(simTrace, traceRow + pointIndex * HAIR_SIM_TRACE_POINT_ROWS + 8u + min(pass, 2u),
                    float4(guidePoints[base + pointIndex].position, pointIndex >= 2u ? guidePoints[base + pointIndex].guideBlend : 0.0f));
            }
            // Step S10a: after the usual passes, another (a collision and a stretch pass) while the largest |strain| is above
            // the tolerance and the pass before improved it by 1% or more, at most HAIR_ROD_GUARD_EXTRA_PASSES more.
            // (Step S11a: not once the frame is futile: they cannot meet the tolerance either.)
            if (guarded && !guardFutile && pass + 1u >= HAIR_STRETCH_PASSES)
            {
                const float next = HairRodGuardStrain(guidePoints, base, pointCount, rig.pins);
                ++workSweeps;
                const bool progress = pass + 1u == HAIR_STRETCH_PASSES || next < guardWorst * HAIR_ROD_GUARD_PROGRESS;
                guardWorst = next;
                if (progress && next > HAIR_ROD_GUARD_TOLERANCE && pass + 1u < HAIR_STRETCH_PASSES + HAIR_ROD_GUARD_EXTRA_PASSES)
                {
                    lastPass = pass + 2u;
                    ++guardExtraPasses;
                }
            }
        }

        // Step S17d: the fast solver's length clamp: no segment ends the substep off its rest length by more than HAIR_FAST_LENGTH_TOLERANCE
        // (what the last collision's push-outs and friction did: up to 5% on the GPU suite without it).
        if (fast && advance)
        {
            HairFastLengthPass(guidePoints, base, pointCount, rig.pins, follow.basis[2], HAIR_FAST_LENGTH_TOLERANCE);
            ++workSweeps;
            // Step S17g: a sliding tie, from its clamp's reaction over the substep (the bend solve's and the stretch passes' pushes on it).
            // Only in the fast solver's kernel (HAIR_SIM_FAST_KERNEL): a second write of `slide` in the loop, dead there, reordered the
            // rod kernels' phis (docs/hair.md, Traps: "one body, several kernels").
#ifdef HAIR_SIM_FAST_KERNEL
            if (rig.sliding && rig.tiePoint + 1u < pointCount)
            {
                slide = HairTieSlide(slide, clampReaction, rigAxis, rig, guideRest, restBase, scale, substepSeconds, pointCount, tieGiving);
            }
#endif
        }

        // Step S7: how far the free ties' members ended the substep past their radius (the passes after the last projection).
        if (rod || fast)
        {
            tieWorst = max(tieWorst, HairProjectFreeTies(guidePoints, base, instance, rig, scale, false));
        }

        // The largest |strain| at the substep's end (step S4d: the frame's end hides what a substep's passes leave).
        if (rod)
        {
            const float endStrain = HairRodGuardStrain(guidePoints, base, pointCount, rig.pins);
            ++workSweeps;
            // Step S10a: a part that still ends above the tolerance is taken back whole and halved, down to one tick.
            if (guarded && endStrain > HAIR_ROD_GUARD_TOLERANCE)
            {
                // Step S10e: no halving once a part is seen to have started inside a collider (HAIR_ROD_GUARD_INSIDE).
                // Step S11a: or with a free point squeezed between two colliders (HAIR_ROD_GUARD_SQUEEZE_*).
                if (!guardFutile)
                {
                    const float partTravel = colliderTravel * ((float)ticks / (float)tickTotal);
                    guardFutile = HairRodGuardStartedInside(simScratch, base, colliderMask, frameShare, HAIR_ROD_GUARD_INSIDE + partTravel);
                    if (!guardFutile && HairRodGuardStartedSqueezed(simScratch, base, pointCount, rig.pins, colliderMask, frameShare, collisionMargin,
                            HAIR_ROD_GUARD_SQUEEZE_BAND + partTravel))
                    {
                        guardFutile = true;
                        guardSqueezed = true;
                    }
                }
                if (ticks > 1u && HairRodGuardMayHalve(guardSplits + guardRetries, guardFutile, askedSubsteps))
                {
                    HairRodGuardRestore(guidePoints, guideFrames, simScratch, base, pointCount);
                    ++workSweeps;
                    slide = slideSaved;
                    airTakenSteps = airTakenSaved;
                    ticks /= 2u;
                    ++guardRetries;
                    continue;
                }
                ++guardCapped;
            }
            substepStrainMax = max(substepStrainMax, endStrain);
        }

        // 7r. The rod solver's frames, after the substep's moves: Newton steps of the twist energy over the frames' turns
        //     until none turns by more than HAIR_ROD_TWIST_TOLERANCE (torque equilibrium), at most HAIR_ROD_TWIST_ITERATIONS.
        if (rod)
        {
            // Exact Newton steps with a line search (step S10c; before, Gauss-Newton steps while the turns were large).
            float turned = 1.0f;
            for (uint iteration = 0u; iteration < HAIR_ROD_TWIST_ITERATIONS; ++iteration)
            {
                turned = HairRodUpdateFrames(guidePoints, guideFrames, rodRests, guideRest, restBase, base, restRow, pointCount, substepRoot,
                    rodParameters, follow.basis[2], true, rig.pins, workEnergy);
                ++twistIterations;
                workSweeps += 2u;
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
                for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
                {
                    float3 nearest;
                    float parameter;
                    float3 normal;
                    gap = min(gap, HairSlotGap(firstbitlow(pending), state.position, frameShare, collisionMargin, normal, nearest, parameter));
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
        // Step S10a: the part is accepted; the next is the largest dyadic part aligned where this one ends.
        if (guarded)
        {
            tick = tickEnd;
            ticks = HairRodGuardNextTicks(tick);
            ++guardSubsteps;
        }

    }
#define HAIR_SIM_LANES_END 1 // (step S17h: the fast kernel's lanes a guide; not the team kernel's copy)
#include "HairShaders/hairSimulateEnd.hlsli"
#undef HAIR_SIM_LANES_END
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairSimulateCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimulate(groupId, groupIndex, HAIR_SOLVER_FAST);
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


// Step S12d: the rod solver with the group's threads working on its guides' points together (hairSimulateTeam.hlsli; hair.sim
// dispatch "team").
#include "HairShaders/hairSimulateOrder.hlsli" // step S16c
#include "HairShaders/hairSimulateTeam.hlsli"

#ifdef HAIR_SIM_SPLIT
#include "HairShaders/hairSimulateSplit.hlsli"
#endif

[shader("compute")]
[numthreads(HAIR_TEAM_THREADS, 1, 1)]
void HairSimulateRodTeamCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimulateTeam(groupId, groupIndex);
}
