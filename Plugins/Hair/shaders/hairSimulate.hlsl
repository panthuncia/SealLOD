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

// Stretch solves a substep. One leaves about 1e-3 of a segment's length on a calm strand, two 1e-5; the third is for
// roots and colliders that jump (a frame that repeats or skips the entity's motion).
#define HAIR_STRETCH_PASSES 3u

#include "HairShaders/hairRootFrame.hlsli"
#include "HairShaders/hairGrid.hlsli"

#include "HairShaders/hairMeshField.hlsli"
#include "HairShaders/hairDrag.hlsli"
#include "HairShaders/hairAir.hlsli"

typedef HairRootSkinMatrix HairSkinMatrix;

// What a collider is (HairColliderMotion::kind): a capsule (a sphere when its ends meet), or a mesh collider's signed
// distance field (step S8a; hairMeshField.hlsli), which takes the instance's slot after its capsules.
#define HAIR_COLLIDER_KIND_CAPSULE 0u
#define HAIR_COLLIDER_KIND_FIELD 1u

// A collider in world space at the previous frame's pose (0) and this frame's (1), and the transform it follows
// (HAIR_COLLIDER_FRAME_*: an index into the HairColliderFrame triple). A field's a0 and a1 are where its mesh space's origin
// is, `rotation` (a quaternion, x y z w) and `scale` how its mesh space is turned and scaled into the world (the same at both
// ends unless the pose path sets them each substep), `field` its row of Hair.MeshColliders.
struct HairColliderMotion
{
    float3 a0;
    float3 b0;
    float3 a1;
    float3 b1;
    float radius;
    uint frame;
    uint kind;
    float4 rotation;
    float scale;
    uint field;
};

float3 HairColliderRotate(float4 q, float3 v)
{
    const float3 t = 2.0f * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

// The signed distance from x to a collider's surface grown by `extra` (the margin) at the substep's frame share, the
// outward normal there, and `surface`: the point of the grown surface the projection puts x on, from inside or out (the
// capsule's axis point plus the normal times the grown radius; for a field, one step along its gradient, x - n gap, which
// leaves an error second order in the gap). `parameter` is a capsule's axis parameter (0 for a field). A field's normal is its gradient, and a point outside
// its box is far from it (HAIR_MESH_FAR).
float HairColliderGap(HairColliderMotion motion, float3 x, float frameShare, float extra, out float3 normal, out float3 surface, out float parameter)
{
    parameter = 0.0f;
    if (motion.kind == HAIR_COLLIDER_KIND_FIELD)
    {
        StructuredBuffer<HairMeshColliderGPU> meshColliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
        const float3 local = HairColliderRotate(float4(-motion.rotation.xyz, motion.rotation.w), x - lerp(motion.a0, motion.a1, frameShare)) / motion.scale;
        float3 gradient;
        uint cell;
        const HairMeshColliderGPU field = meshColliders[motion.field];
        const float d = HairMeshFieldDistance(field, local, frameShare, gradient, cell);
        normal = HairSafeNormalize(HairColliderRotate(motion.rotation, gradient), float3(0.0f, 1.0f, 0.0f));
        const float gap = d >= HAIR_MESH_FAR ? HAIR_MESH_FAR : d * motion.scale - extra;
        if (gap >= HAIR_MESH_FAR || gap > 1.0e-3f)
        {
            surface = gap >= HAIR_MESH_FAR ? x : x - normal * gap; // (no caller moves a point this far from the surface onto it)
            return gap;
        }
        // The point on the grown surface: Newton steps along the gradient (a trilinear field's gradient is shorter than 1 in
        // creases and near thin parts, where one step of the gap would leave a point inside), at most three, each at most
        // twice the gap.
        float3 s = local;
        float sd = d - extra / motion.scale;
        float3 sg = gradient;
        [unroll]
        for (uint k = 0u; k < 3u; ++k)
        {
            const float g2 = dot(sg, sg);
            if (abs(sd) < 1.0e-4f * field.voxel || g2 < 1.0e-8f)
            {
                break;
            }
            s -= sg * (sd / max(g2, 0.25f));
            uint ignored;
            sd = HairMeshFieldDistance(field, s, frameShare, sg, ignored) - extra / motion.scale;
        }
        surface = lerp(motion.a0, motion.a1, frameShare) + HairColliderRotate(motion.rotation, s * motion.scale);
        return gap;
    }
    float3 nearest;
    const float radius = motion.radius + extra;
    const float gap = HairCapsuleDistance(x, lerp(motion.a0, motion.a1, frameShare), lerp(motion.b0, motion.b1, frameShare), radius, nearest, parameter);
    normal = HairSafeNormalize(x - nearest, float3(0.0f, 1.0f, 0.0f));
    surface = nearest + normal * radius;
    return gap;
}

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
    const float3 local = HairColliderRotate(float4(-motion.rotation.xyz, motion.rotation.w), x - lerp(motion.a0, motion.a1, frameShare)) / motion.scale;
    float3 gradient;
    uint cell;
    HairMeshFieldDistance(field, local, frameShare, gradient, cell);
    return HairColliderRotate(motion.rotation, HairMeshSurfaceStep(field, local, cell, substepDivisor)) * motion.scale;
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
    const float near = extra + meshColliders[motion.field].voxel * motion.scale;
    return startGap < near && endGap < near && dot(startNormal, endNormal) < -0.5f && dot(end - start, startNormal) < 0.0f;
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
#include "HairShaders/hairContact.hlsli"

// Step S10e (HAIR_ROD_GUARD_INSIDE in HairRodShared.h): whether the guarded part that just ended started with the guide's
// point 1 (its second kinematic point, held on the root frame) more than `depth` inside a collider's surface, from the start
// position HairRodGuardSave kept, against the colliders as the part leaves them. A shorter part does not fix that: point 2 is
// put out of the collider whatever the step, and point 1 pulls its segment long.
bool HairRodGuardStartedInside(RWStructuredBuffer<float4> scratch, uint base,
    HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE], uint colliderCount, float frameShare, float depth)
{
    const float3 start = scratch[HairRodScratchSlot(base + 1u) + HAIR_ROD_SCRATCH_GUARD].xyz;
    for (uint c = 0u; c < colliderCount; ++c)
    {
        float3 normal;
        float3 surface;
        float parameter;
        if (HairColliderGap(motions[c], start, frameShare, 0.0f, normal, surface, parameter) < -depth)
        {
            return true;
        }
    }
    return false;
}

// The rigid motion over the frame of the transform a collider follows (the entity's, or its attach bone's; or the
// instance's body entity's), for the motion of the collider's material point under a point in contact: this frame's
// transform's inverse takes a world point to the colliders' rest space, and `change` (this frame's transform less the
// previous one, the root shift on it) takes that point to how far its material point moves over the frame.
// For a frame that turns (the pose path, step S4d), `posed`: the substep's motion is the pose path's from `from` (the last
// substep's pose) to `to` (this one's), and the linear share of the frame's is not used.
struct HairColliderFrame
{
    float3x3 inverseLinear;
    float3 translation;
    float3x3 changeLinear;
    float3 changeTranslation;
    HairRodPose from;
    HairRodPose to;
    uint posed;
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
    frame.from = (HairRodPose)0;
    frame.to = (HairRodPose)0;
    frame.posed = 0u;
    return frame;
}

// How far the material point under `position` moves in one substep, `substepDivisor` of which make the frame.
float3 HairColliderSurfaceStep(HairColliderFrame frame, float3 position, float substepDivisor)
{
    if (frame.posed != 0u)
    {
        return position - HairRodPoseCarry(frame.to, frame.from, position); // where the substep's pose path took it from
    }
    const float3 rest = mul(position - frame.translation, frame.inverseLinear);
    return (mul(rest, frame.changeLinear) + frame.changeTranslation) / substepDivisor;
}

// A row-vector transform (rotation and uniform scale, then translation) as a pose (step S4d, the pose path), its
// translation moved by `shift` (the root shift of the frame's previous pose).
HairRodPose HairPoseOf(float4x4 transform, float3 shift)
{
    HairRodPose pose;
    pose.scale = HairModelScale(transform);
    const float inverse = 1.0f / max(pose.scale, 1.0e-12f);
    pose.rotation = HairQuatFromColumns(transform[0].xyz * inverse, transform[1].xyz * inverse, transform[2].xyz * inverse);
    pose.translation = transform[3].xyz + shift;
    return pose;
}

#include "HairShaders/hairCosserat.hlsli"

// Step S7: a guide's rig, as the simulate pass uses it (the rod solver only; docs/hair.md, "Ties, bundles and braids (S7)").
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
    // Step S9: the solver's scratch rows are lent for the frame (HairInstanceGPU::simScratchBase); an instance of the far tier
    // (the current solver) has none and does not need any. The current solver keeps the frames of an instance whose rows
    // have them (HAIR_SIM_FLAG_ROD: the frame's solver keeps frames, and the far tier carries them).
    if (framed && instance.simScratchBase == HAIR_INVALID_INDEX)
    {
        return;
    }
    g_HairScratchShift = instance.simScratchBase - instance.guidePointBase;
    const bool keepsFrames = framed || (instance.simFlags & HAIR_SIM_FLAG_ROD) != 0u;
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
    // Stage 4 M1: the drag in the rod solve's mass (hairRod.hlsli's HairRodSolveWeight), with the physical drag only.
    g_HairDragInSolve = rod && sim.dragModel == HAIR_DRAG_MODEL_PHYSICAL && (sim.airFlags & HAIR_SIM_AIR_DRAG_IN_SOLVE) != 0u;
    g_HairFieldFaces = rod && (sim.testFlags & HAIR_SIM_TEST_FIELD_FACES) != 0u; // step S10e
    const uint strandRow = guideStrandIndices[instance.guideBase + rank];
    const HairStrandRecord strand = strands[instance.strandBase + strandRow];
    const HairClusterHeader cluster = clusters[instance.clusterBase + strand.clusterIndex];
    // A guide's rest points are its own rows (Hair.GuideRestPoints, step S4f), parallel to its rod rest rows.
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    const uint restRow = instance.guideRestBase + range.offset;
    const uint restBase = restRow;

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
    // Step S7: the guide's pins and ties (the rod solver's only).
    HairRigGuide rig = (HairRigGuide)0;
    rig.tie = HAIR_INVALID_INDEX;
    rig.tiePoint = HAIR_INVALID_INDEX;
    rig.clampFirst = HAIR_INVALID_INDEX;
    if (rod)
    {
        rig = HairLoadRigGuide(instance, rank);
    }
    // A bundle's rod collides at its radius past the margin.
    const float collisionMargin = sim.collisionMargin + rig.radius * scale;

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

    // The collective grid (step S5; the grid pass filled it this frame from the rows as they are now, before this pass):
    // each point's velocity changes once, before the substeps, by the PIC share of the other guides' velocity in its cells
    // and the pressure's push out of cells denser than the threshold. The guide's own amounts are worked out again from
    // the same rows and left out, so a guide alone in its cells is not changed; a group moving as one has nothing to
    // exchange. The change goes into the velocity the integration takes (solverPrevious), the rows are not otherwise moved.
    uint gridPoints = 0u;
    float gridPicSum = 0.0f;
    float gridPressureSum = 0.0f;
    if (!reset && (sim.gridPicShare > 0.0f || sim.gridPressureStep > 0.0f) && instance.gridResolution != 0u && sim.stepCount != 0u &&
        pointCount >= 3u && pointCount <= HAIR_MAX_GUIDE_SEGMENTS + 1u)
    {
        StructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
        const HairGridStateGPU gridState = gridStates[instanceIndex];
        if (gridState.frame == sim.frameNumber && gridState.cellBase == instance.gridCellBase &&
            gridState.resolution == instance.gridResolution)
        {
            StructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
            const float threshold = sim.gridThreshold * (float)gridState.restMassMax;
            const float3 reference = HairGridReferenceVelocity(object.model, object.prevModel, sim.gridFrameSeconds);
            const float substepSeconds = guidePoints[base + 2u].solverSeconds;
            float3 change[HAIR_MAX_GUIDE_SEGMENTS + 1u];
            uint j;
            for (j = 2u; j < pointCount; ++j)
            {
                const HairGuidePoint state = guidePoints[base + j];
                const HairGridPlace place = HairGridPlaceOf(state.position, gridState.origin, instance.gridVoxel);
                const float3 velocity = HairGridPointVelocity(state, substepSeconds, reference);
                // The guide's own amounts in this point's eight cells.
                int4 own[8];
                uint corner;
                for (corner = 0u; corner < 8u; ++corner)
                {
                    own[corner] = int4(0, 0, 0, 0);
                }
                for (uint k = 0u; k < pointCount; ++k)
                {
                    const HairGuidePoint other = guidePoints[base + k];
                    const HairGridPlace otherPlace = HairGridPlaceOf(other.position, gridState.origin, instance.gridVoxel);
                    const int3 offset = otherPlace.base - place.base;
                    if (any(abs(offset) > 1))
                    {
                        continue;
                    }
                    const float massUnits = guideRest[restBase + k].w * instance.gridMassScale;
                    const float3 otherVelocity = HairGridPointVelocity(other, substepSeconds, reference);
                    for (uint otherCorner = 0u; otherCorner < 8u; ++otherCorner)
                    {
                        const int3 at = offset + int3(otherCorner & 1u, (otherCorner >> 1u) & 1u, (otherCorner >> 2u) & 1u);
                        if (any(at < 0) || any(at > 1) ||
                            HairGridCornerCell(otherPlace.base.x, otherPlace.base.y, otherPlace.base.z, otherCorner, instance.gridResolution) == HAIR_INVALID_INDEX)
                        {
                            continue;
                        }
                        own[(uint)at.x + 2u * (uint)at.y + 4u * (uint)at.z] += HairGridCornerAmounts(otherPlace, otherCorner, massUnits, otherVelocity);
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
                    const uint row = (instance.gridCellBase + cell) * HAIR_GRID_CHANNELS;
                    const int totalMass = asint(grid[row + HAIR_GRID_MASS]);
                    const int4 others = int4(totalMass, asint(grid[row + HAIR_GRID_MOMENTUM]), asint(grid[row + HAIR_GRID_MOMENTUM + 1u]),
                        asint(grid[row + HAIR_GRID_MOMENTUM + 2u])) - own[corner];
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
                // Step S10d (hair.sim grid_pic_skip_held, off): none for a point its colliders held in the last substep.
                if ((sim.gridFlags & HAIR_SIM_GRID_SKIP_HELD) != 0u && state.guideBlend > 0.0f)
                {
                    pic = float3(0.0f, 0.0f, 0.0f);
                }
                push *= sim.gridPressureStep;
                change[j] = substepSeconds > 0.0f ? pic + push : float3(0.0f, 0.0f, 0.0f);
                gridPicSum += length(pic);
                gridPressureSum += length(push);
            }
            // Then every point's change at once: the amounts above read the rows as the grid saw them.
            for (j = 2u; j < pointCount; ++j)
            {
                if (any(change[j] != 0.0f))
                {
                    guidePoints[base + j].solverPrevious -= change[j] * substepSeconds;
                }
            }
            gridPoints = pointCount - 2u;
        }
    }

    // Stage 4 M1 (docs/hair.md, "Volumetric wind and shielding (M1)"), with the physical drag: the air each point sees this frame.
    // Inside the groom the air among the fibres moves with the hair about it, and the free air's velocity relative to that
    // reaches a point by the share the grid's air pass marched to its cell, its transmittance T: u = v + T (u_free - v), v the
    // hair's local mean velocity. Both are gathered trilinearly once, from the rows as the frame starts: v from the grid's mass
    // and momentum (the point's own guide included: the air in a cell moves with all the hair in it), T from Hair.GridAir (the
    // root mean square of the corners). An
    // instance without a grid this frame (the far tier) takes its entity's velocity and its asset's measured mean
    // transmittance (HairInstanceGPU::airFarTransmittance). Kept in each point's HAIR_ROD_SCRATCH_AIR row for the substeps.
    // Stage 4 M2 (docs/hair.md, "Local airflow (M2)"): an instance with a local air field (the near tier, hair.medium airflow)
    // reads its velocity instead, by airFieldWeight (ramped as it enters or leaves the field): air = (1 - w) (v + T (u_free - v))
    // + w u_field, kept as the same row (velocity r, transmittance t) so that the substeps' arithmetic is unchanged. The field's
    // air is the air at the fibres: the exchange that made it took the momentum the hair takes from it, so no transmittance
    // applies on top (the hair's own implicit drag toward it takes what the field's air lost, HairAirExchangeShare).
    const HairAirSource airSource = HairMakeAirSource(sim, HAIR_WIND_FRAME, instanceIndex);
    const bool physicalDrag = sim.dragModel == HAIR_DRAG_MODEL_PHYSICAL;
    const bool shielded = framed && physicalDrag && sim.airShieldScale > 0.0f;
    const bool fieldAir = framed && physicalDrag && (instance.airFieldFlags & HAIR_AIR_FIELD_LIVE) != 0u && instance.airFieldWeight > 0.0f;
    const bool airRows = framed && physicalDrag && (shielded || g_HairDragInSolve || fieldAir);
    uint fieldPoints = 0u;
    float fieldRelativeMax = 0.0f; // m/s: the fastest air relative to a point, for sleep
    uint airPoints = 0u;
    float airSum = 0.0f;
    float airSquares = 0.0f;
    uint leewardPoints = 0u;
    float leewardSum = 0.0f;
    uint innerPoints = 0u;
    float innerForce = 0.0f;
    float outerForce = 0.0f;
    float airTaken = 0.0f; // N, along the free relative flow (a measure)
    // Stage 4 M3: the porous coupling for the guides that read the local air field (HAIR_ROD_SCRATCH_POROUS).
    const bool porousAir = fieldAir && (sim.airFlags & HAIR_SIM_AIR_POROUS) != 0u;
    float airTakenSteps = 0.0f; // N s: the drag's momentum along each point's free relative flow over the substeps (a measure)
    if (airRows && pointCount >= 3u && pointCount <= HAIR_MAX_GUIDE_SEGMENTS + 1u)
    {
        RWStructuredBuffer<float4> airScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH];
        const float3 reference = HairGridReferenceVelocity(object.model, object.prevModel, sim.gridFrameSeconds);
        HairGridStateGPU gridState = (HairGridStateGPU)0;
        bool gridded = false;
        if ((shielded || fieldAir) && !reset && instance.gridResolution != 0u)
        {
            StructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
            gridState = gridStates[instanceIndex];
            gridded = gridState.frame == sim.frameNumber && gridState.cellBase == instance.gridCellBase && gridState.resolution == instance.gridResolution;
        }
        StructuredBuffer<uint> airGrid = ResourceDescriptorHeap[HAIR_SIM_GRID];
        StructuredBuffer<float> gridAir = ResourceDescriptorHeap[HAIR_GRID_AIR];
        const float3 centre = mul(float4(instance.gridCentre, 1.0f), object.model).xyz;
        const float frameTime = sim.time + sim.stepSeconds * (float)sim.stepCount;
        for (uint j = 2u; j < pointCount; ++j)
        {
            const HairGuidePoint state = guidePoints[base + j];
            float3 hairVelocity = shielded ? reference : float3(0.0f, 0.0f, 0.0f);
            float transmittance = shielded ? instance.airFarTransmittance : 1.0f;
            if (gridded && !shielded)
            {
                hairVelocity = float3(0.0f, 0.0f, 0.0f);
                transmittance = 1.0f; // M1's air without shielding: the free air
            }
            else if (gridded)
            {
                const HairGridPlace place = HairGridPlaceOf(state.position, gridState.origin, instance.gridVoxel);
                float mass = 0.0f;
                float3 momentum = float3(0.0f, 0.0f, 0.0f);
                float shade = 0.0f;
                float weights = 0.0f;
                for (uint corner = 0u; corner < 8u; ++corner)
                {
                    const uint cell = HairGridCornerCell(place.base.x, place.base.y, place.base.z, corner, instance.gridResolution);
                    if (cell == HAIR_INVALID_INDEX)
                    {
                        continue;
                    }
                    const float weight = HairVolumeCornerWeight(place.fraction.x, place.fraction.y, place.fraction.z, corner);
                    const uint row = (instance.gridCellBase + cell) * HAIR_GRID_CHANNELS;
                    mass += weight * (float)asint(airGrid[row + HAIR_GRID_MASS]);
                    momentum += weight * float3((float)asint(airGrid[row + HAIR_GRID_MOMENTUM]), (float)asint(airGrid[row + HAIR_GRID_MOMENTUM + 1u]),
                        (float)asint(airGrid[row + HAIR_GRID_MOMENTUM + 2u]));
                    const float cellShade = gridAir[instance.gridCellBase + cell];
                    shade += weight * cellShade * cellShade;
                    weights += weight;
                }
                if (mass > 0.0f)
                {
                    hairVelocity = momentum * (HAIR_GRID_VELOCITY_UNIT / mass) + reference;
                }
                // The root mean square of the corners' and not their mean: a point takes the corners' drag, which goes as T^2 in
                // the form-drag range, so its fibres take what the cells' fibres took (the mean of T loses up to half of it
                // where neighbouring cells differ, as they do across the few millimetres of hair that stop the air).
                transmittance = weights > 0.0f ? saturate(sqrt(shade / weights)) : 1.0f;
            }
            if (gridded)
            {
                // Stage 4 M2: the field's air, blended with M1's by the instance's weight (above). metricShade is the share of
                // the free air's velocity relative to the hair about the point that reaches it, for M1's measures.
                const float3 freeNow = HairAirVelocity(sim, airSource, state.position, frameTime, 1.0f);
                const float3 meanHair = hairVelocity;
                float metricShade = transmittance;
                if (fieldAir)
                {
                    const float3 field = HairAirFieldVelocity(airGrid, instance.gridCellBase, gridState.airOrigin, instance.gridVoxel,
                        instance.gridResolution, state.position, freeNow);
                    const float w = saturate(instance.airFieldWeight);
                    const float t = (1.0f - w) * transmittance;
                    hairVelocity = ((1.0f - w) * (1.0f - transmittance) * meanHair + w * field) / max(1.0f - t, 1.0e-6f);
                    transmittance = t;
                    const float3 seen = hairVelocity + t * (freeNow - hairVelocity);
                    const float3 flowFree = freeNow - meanHair;
                    const float flowSquared = dot(flowFree, flowFree);
                    metricShade = flowSquared > 1.0e-8f ? saturate(dot(seen - meanHair, flowFree) / flowSquared) : 1.0f;
                    const float3 pointVelocity = state.solverSeconds > 0.0f ? (state.position - state.solverPrevious) / state.solverSeconds : float3(0.0f, 0.0f, 0.0f);
                    fieldRelativeMax = max(fieldRelativeMax, length(seen - pointVelocity));
                    ++fieldPoints;
                    if (porousAir)
                    {
                        // Stage 4 M3: the fibre volume fraction about the point (the grid's fibre volume, trilinear; a unit is
                        // 1 / gridMassScale metres of fibre of diameter (rho_f d / mu) nu), times the field's weight so that the
                        // array's drag fades in and out with the field, and the free relative flow's direction for the measure.
                        const HairGridPlace fibrePlace = HairGridPlaceOf(state.position, gridState.origin, instance.gridVoxel);
                        float volume = 0.0f;
                        for (uint corner = 0u; corner < 8u; ++corner)
                        {
                            const uint cell = HairGridCornerCell(fibrePlace.base.x, fibrePlace.base.y, fibrePlace.base.z, corner, instance.gridResolution);
                            if (cell != HAIR_INVALID_INDEX)
                            {
                                volume += HairVolumeCornerWeight(fibrePlace.fraction.x, fibrePlace.fraction.y, fibrePlace.fraction.z, corner) *
                                    (float)max(asint(airGrid[(instance.gridCellBase + cell) * HAIR_GRID_CHANNELS + HAIR_GRID_FIBRE_VOLUME]), 0);
                            }
                        }
                        const float diameter = instance.dragReynoldsPerSpeed * sim.airKinematicViscosity;
                        const float fraction = volume * scale * 0.78539816f * diameter * diameter /
                            max(instance.gridMassScale * instance.gridVoxel * instance.gridVoxel * instance.gridVoxel, 1.0e-30f);
                        const float flowLength = sqrt(flowSquared);
                        airScratch[HairRodScratchSlot(base + j) + HAIR_ROD_SCRATCH_POROUS] =
                            float4(fraction * w, flowLength > 1.0e-4f ? flowFree / flowLength : float3(0.0f, 0.0f, 0.0f));
                    }
                }
                // The measures: where the air reaches, downwind of the groom's centre (behind the head) or not, and the drag on
                // inner and outer points (per unit mass, as on a fibre across the flow, at the point's last velocity).
                const float3 free = freeNow;
                const float3 velocity = state.solverSeconds > 0.0f ? (state.position - state.solverPrevious) / state.solverSeconds : float3(0.0f, 0.0f, 0.0f);
                const float3 relative = hairVelocity + transmittance * (free - hairVelocity) - velocity;
                const float speed = length(relative);
                StructuredBuffer<HairGuideRodRest> exposureRests = ResourceDescriptorHeap[HAIR_GUIDE_ROD_REST];
                const float exposure = (sim.airFlags & HAIR_SIM_AIR_GUIDE_EXPOSURE) != 0u ? HairRodRestExposure(exposureRests[restRow + j].mass) : instance.dragExposure;
                const float force = HairDragRateAcross(speed, instance.dragViscousRate * exposure, instance.dragReynoldsPerSpeed) * speed;
                // The point's mass: the fibre it stands for (metres, groom space) times the fibre's mass per length,
                // rho_f nu / viscousRate (mu / (mu / lambda)), at the entity's scale.
                const float3 flow = free - meanHair;
                const float flowSpeed = length(flow);
                if (flowSpeed > 1.0e-4f && speed > 0.0f)
                {
                    airTaken += guideRest[restBase + j].w * scale * sim.airDensity * sim.airKinematicViscosity / max(instance.dragViscousRate, 1.0e-12f) *
                        force * dot(relative / speed, flow / flowSpeed);
                }
                ++airPoints;
                airSum += metricShade;
                airSquares += metricShade * metricShade;
                if (dot(state.position - centre, free - reference) > 0.0f)
                {
                    ++leewardPoints;
                    leewardSum += metricShade;
                }
                if (metricShade < 0.5f)
                {
                    ++innerPoints;
                    innerForce += force;
                }
                else
                {
                    outerForce += force;
                }
            }
            if (porousAir && !gridded)
            {
                airScratch[HairRodScratchSlot(base + j) + HAIR_ROD_SCRATCH_POROUS] = float4(0.0f, 0.0f, 0.0f, 0.0f); // stage 4 M3: no fibres known
            }
            airScratch[HairRodScratchSlot(base + j) + HAIR_ROD_SCRATCH_AIR] = HairRodPackAir(hairVelocity, transmittance, 1.0f);
        }
    }

    // The frame the renderer calls previous is not always the one this guide was last simulated in: the entity's row
    // comes from a published version of the scene, and a frame can bind the version of the frame before again, or skip
    // one. So the root starts each frame from where the simulation left it, and `rootShift` is how far that is from the
    // previous root frame: the previous pose of everything else that follows the entity is moved by it too.
    float3 rootShift = float3(0.0f, 0.0f, 0.0f);
    float3 rootMove = float3(0.0f, 0.0f, 0.0f); // how far the root goes this frame
    float fastest = 0.0f;                       // the guide's fastest point, m/s
    float restChords = 0.0f;                    // the rest chords' sum (groom space): the rod's material length (step S4f)
    float3 restBefore = float3(0.0f, 0.0f, 0.0f);
    // Whether time passes this frame. A frame whose time has not filled a step yet takes none, and the hair then goes
    // with its root as it is: every point moves as the root does.
    const bool advance = sim.stepCount != 0u;
    uint pointIndex;
    for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
    {
        const float3 rest = guideRest[restBase + pointIndex].xyz;
        restChords += pointIndex > 0u ? distance(rest, restBefore) : 0.0f;
        restBefore = rest;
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
    const uint capsuleCount = min(instance.colliderCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    // The body the instance's `body` colliders follow (hair.colliders body_entity): another entity's transform, with its
    // previous one as the frame before bound it (Hair.SimPrevious), and no root shift (that is the head's). Without one
    // they follow the instance's.
    float4x4 bodyTransform = colliderTransform;
    float4x4 previousBodyTransform = previousColliderTransform;
    bool collidersTeleported = false; // step S10f: a body or field placed this frame, not swept
    float3 bodyShift = rootShift;
    float bodyScale = scale;
    if (instance.bodyObjectIndex != HAIR_INVALID_INDEX)
    {
        const PerObjectBuffer bodyObject = HairSimPreviousModel(perObject[instance.bodyObjectIndex], simPrevious[instance.bodyPreviousRow]);
        bodyTransform = bodyObject.model;
        previousBodyTransform = bodyObject.prevModel;
        bodyShift = float3(0.0f, 0.0f, 0.0f);
        bodyScale = HairModelScale(bodyObject.model);
        // Step S10e: a body that went further this frame than the substeps can follow (HAIR_SIM_COLLIDER_TELEPORT) is put
        // where it is and not swept through the hair: a teleported prop, or the first frame after body_entity names an
        // entity whose previous pose is far away (sweeping such a body took 64 substeps of halved parts: a device hang).
        if (distance(bodyTransform[3].xyz, previousBodyTransform[3].xyz) > HAIR_SIM_COLLIDER_TELEPORT)
        {
            previousBodyTransform = bodyTransform;
            collidersTeleported = true; // step S10f: wakes guides asleep (sleep, below)
        }
    }
    // Step S8a: the mesh collider (hair.mesh_collider), in its entity's mesh space: that entity's model matrix (not a bone's),
    // with its previous one as the frame before bound it, and the root shift when it is the instance's own entity.
    StructuredBuffer<HairMeshColliderGPU> meshColliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    const bool hasField = instance.meshColliderRow != HAIR_INVALID_INDEX && capsuleCount < HAIR_MAX_COLLIDERS_PER_INSTANCE &&
        (meshColliders[instance.meshColliderRow].flags & (HAIR_MESH_COLLIDER_FLAG_READY | HAIR_MESH_COLLIDER_FLAG_MEASURE_ONLY)) == HAIR_MESH_COLLIDER_FLAG_READY;
    float4x4 fieldTransform = object.model;
    float4x4 previousFieldTransform = object.prevModel;
    float3 fieldShift = rootShift;
    float fieldTravel = 0.0f; // mesh units: its proxy's own motion in mesh space this frame (skinning)
    if (hasField)
    {
        const HairMeshColliderGPU field = meshColliders[instance.meshColliderRow];
        if (field.objectIndex != instance.perObjectIndex)
        {
            PerObjectBuffer fieldObject = perObject[field.objectIndex];
            if (field.previousRow != HAIR_INVALID_INDEX)
            {
                fieldObject = HairSimPreviousModel(fieldObject, simPrevious[field.previousRow]);
            }
            fieldTransform = fieldObject.model;
            previousFieldTransform = fieldObject.prevModel;
            fieldShift = float3(0.0f, 0.0f, 0.0f);
            if (distance(fieldTransform[3].xyz, previousFieldTransform[3].xyz) > HAIR_SIM_COLLIDER_TELEPORT)
            {
                previousFieldTransform = fieldTransform; // step S10e: as a body's, above
                collidersTeleported = true;
            }
        }
        fieldTravel = field.travel;
    }
    HairColliderFrame colliderFrames[HAIR_COLLIDER_FRAME_COUNT];
    colliderFrames[HAIR_COLLIDER_FRAME_ENTITY] = HairMakeColliderFrame(colliderTransform, previousColliderTransform, rootShift);
    colliderFrames[HAIR_COLLIDER_FRAME_BODY] = HairMakeColliderFrame(bodyTransform, previousBodyTransform, bodyShift);
    colliderFrames[HAIR_COLLIDER_FRAME_FIELD] = HairMakeColliderFrame(fieldTransform, previousFieldTransform, fieldShift);
    // The rigid pose within the frame (step S4d's pose path; since step S4e the only path): the head's (the entity's, or its
    // attach bone's) and the body's, each from the frame's previous pose (the root shift on it) to this one, interpolated at
    // every substep and not the chord of every point it moves: the pins, the shape pull's goal, the colliders and their
    // material points all take it. A frame whose transform does not turn keeps the chord, which is then the same path.
    HairRodPose headStart = HairPoseOf(previousColliderTransform, rootShift);
    HairRodPose headEnd = HairPoseOf(colliderTransform, float3(0.0f, 0.0f, 0.0f));
    HairRodPose bodyStart = HairPoseOf(previousBodyTransform, bodyShift);
    HairRodPose bodyEnd = HairPoseOf(bodyTransform, float3(0.0f, 0.0f, 0.0f));
    const bool headPosed = any((float3x3)colliderTransform != (float3x3)previousColliderTransform);
    const bool bodyPosed = any((float3x3)bodyTransform != (float3x3)previousBodyTransform);
    HairRodPose fieldStart = HairPoseOf(previousFieldTransform, fieldShift);
    HairRodPose fieldEnd = HairPoseOf(fieldTransform, float3(0.0f, 0.0f, 0.0f));
    const bool fieldPosed = hasField && any((float3x3)fieldTransform != (float3x3)previousFieldTransform);
    HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE];
    // How far any collider goes over the frame: the furthest either end of its axis does (the capsule is the set of
    // points within its radius of the axis, so no part of it goes further). The substeps below keep that under
    // HAIR_SIM_SUBSTEP_TRAVEL each.
    float colliderTravel = 0.0f;
    uint colliderIndex;
    for (colliderIndex = 0u; colliderIndex < HAIR_MAX_COLLIDERS_PER_INSTANCE; ++colliderIndex)
    {
        HairColliderMotion motion = (HairColliderMotion)0;
        if (colliderIndex < capsuleCount)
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
        else if (hasField && colliderIndex == capsuleCount)
        {
            // The field: its mesh space's origin at both ends, its turn and scale this frame (the pose path sets them each
            // substep when it turns). Its travel: the furthest a corner of its box goes rigidly, and its own skinning's.
            const HairMeshColliderGPU field = meshColliders[instance.meshColliderRow];
            motion.kind = HAIR_COLLIDER_KIND_FIELD;
            motion.field = instance.meshColliderRow;
            motion.frame = HAIR_COLLIDER_FRAME_FIELD;
            motion.a0 = fieldStart.translation;
            motion.a1 = fieldEnd.translation;
            motion.b0 = motion.a0;
            motion.b1 = motion.a1;
            motion.rotation = float4(fieldEnd.rotation.v, fieldEnd.rotation.w);
            motion.scale = fieldEnd.scale;
            const float3 extent = float3(field.resolutionX, field.resolutionY, field.resolutionZ) * field.voxel;
            for (uint corner = 0u; corner < 8u; ++corner)
            {
                const float3 local = field.origin + extent * float3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
                colliderTravel = max(colliderTravel, distance(mul(float4(local, 1.0f), previousFieldTransform).xyz + fieldShift,
                    mul(float4(local, 1.0f), fieldTransform).xyz));
            }
            colliderTravel = max(colliderTravel, fieldTravel * fieldEnd.scale);
        }
        motions[colliderIndex] = motion;
    }
    const uint colliderCount = capsuleCount + (hasField ? 1u : 0u);

    // Step S9, sleep: a simulated guide whose fastest point has stayed under sleepSpeed for sleepSteps steps in a row with
    // nothing to move it (its root, its colliders and its mesh field still, no global change, the grid giving it nothing,
    // no blend) takes no substeps. Its rows keep their place at rest (the loop above made the previous position the
    // position; the velocity is zeroed below), and it wakes in the first frame anything would move it, from exactly there.
    // A frame that takes no step keeps the count. A rig's guides sleep together, by wave (a free tie's members share one).
    // (Stage 4 M0: where this guide's air comes from, airSource, is taken above.)
    const bool wasAsleep = (guideState & HAIR_GUIDE_STATE_ASLEEP) != 0u;
    bool asleep = false;
    {
        const uint sleepSteps = sim.sleepControl & HAIR_SIM_SLEEP_STEPS_MASK;
        const bool undisturbed = !reset && !promoted && sim.sleepSpeed > 0.0f && sleepSteps != 0u &&
            (sim.sleepControl & (HAIR_SIM_SLEEP_WAKE_ALL | HAIR_SIM_SLEEP_GUSTY)) == 0u && (instance.simFlags & HAIR_SIM_FLAG_NO_SLEEP) == 0u &&
            !airSource.procedural && // stage 4 M0: the ProceduralWind field may change in any frame
            (guideState & (HAIR_GUIDE_STATE_PROMOTING | HAIR_GUIDE_STATE_DEMOTING | HAIR_GUIDE_STATE_CHANGED)) == 0u &&
            !headPosed && !bodyPosed && !fieldPosed && dot(rootMove, rootMove) == 0.0f && dot(rootShift, rootShift) == 0.0f &&
            colliderTravel == 0.0f && !collidersTeleported;
        uint quiet = (guideState & HAIR_GUIDE_STATE_QUIET_MASK) >> HAIR_GUIDE_STATE_QUIET_SHIFT;
        if (!undisturbed)
        {
            quiet = 0u;
        }
        else if (advance)
        {
            // (Stage 4 M2: and no point sees the field's air move relative to it faster than air_sleep_speed.)
            quiet = fastest < sim.sleepSpeed && gridPicSum < sim.sleepSpeed && fieldRelativeMax < sim.airSleepSpeed
                ? min(quiet + sim.stepCount, 255u) : 0u;
        }
        asleep = undisturbed && quiet >= sleepSteps;
        if ((instance.simFlags & HAIR_SIM_FLAG_RIG) != 0u)
        {
            asleep = WaveActiveAllTrue(asleep);
        }
        guideState = (guideState & ~(HAIR_GUIDE_STATE_QUIET_MASK | HAIR_GUIDE_STATE_ASLEEP)) | (quiet << HAIR_GUIDE_STATE_QUIET_SHIFT) |
            (asleep ? HAIR_GUIDE_STATE_ASLEEP : 0u);
        guidePoints[base].guideState = guideState;
        if (asleep)
        {
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                guidePoints[base + pointIndex].solverPrevious = guidePoints[base + pointIndex].position;
            }
        }
    }

    // Step S10b, guide contacts (hairContact.hlsl; docs/hair.md, "Guide contacts"): the contact pass's moves (a penetration
    // pushed back with the velocity kept: the previous position moves with the point) once, before the substeps; each point's
    // impulse is taken over the frame as an acceleration in the integration (contactAcceleration). A guide asleep takes
    // neither (it holds still, as a support would).
    const bool contacts = rod && advance && !asleep && !reset && !promoted && pointCount >= 3u &&
        (instance.simFlags & HAIR_SIM_FLAG_CONTACTS) != 0u && instance.contactBase != HAIR_INVALID_INDEX;
    const uint contactRow = instance.contactBase + (base - instance.guidePointBase);
    const float contactSeconds = max(sim.stepSeconds * (float)sim.stepCount, 1.0e-6f);
    if (contacts)
    {
        StructuredBuffer<int4> contactLoad = ResourceDescriptorHeap[HAIR_CONTACT_LOAD];
        for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
        {
            const int4 moved = contactLoad[2u * (contactRow + pointIndex) + 1u];
            if (HairRodBit(rig.pins, pointIndex) || all(moved.xyz == 0))
            {
                continue;
            }
            float3 move = float3(moved.xyz) * HAIR_CONTACT_MOVE_UNIT;
            move *= min(1.0f, HAIR_CONTACT_MOVE_LIMIT / max(length(move), 1.0e-12f));
            guidePoints[base + pointIndex].position += move;
            guidePoints[base + pointIndex].solverPrevious += move;
        }
    }

    // The rod solver's frames: last frame's become the previous ones; a guide that starts, or is promoted, takes frames
    // parallel transported along where its points are.
    RWStructuredBuffer<float4> guideFrames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES];
    StructuredBuffer<HairGuideRodRest> rodRests = ResourceDescriptorHeap[HAIR_GUIDE_ROD_REST];
    const HairQuat rootRotation = HairRodRootRotation(follow);
    const HairQuat previousRootRotation = HairRodRootRotation(previousFollow);
    if (keepsFrames && pointCount >= 3u)
    {
        if (reset || promoted || (framed && (instance.simFlags & HAIR_SIM_FLAG_TIER_ENTER) != 0u))
        {
            HairRodResetFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, rootRotation, follow.basis[2], 0u);
            HairRodResetFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, previousRootRotation, follow.basis[2], 1u);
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
    // (Step S10e: a guide whose last frame could not meet the guard's tolerance leaves its fastest point out: see
    // HAIR_GUIDE_STATE_FRUSTRATED.)
    const bool frustrated = rod && (guideState & HAIR_GUIDE_STATE_FRUSTRATED) != 0u;
    const float travel = advance
        ? max(max(length(rootMove), frustrated ? 0.0f : fastest * sim.stepSeconds * (float)sim.stepCount), colliderTravel) : 0.0f;
    uint substepCount = reset || pointCount < 3u || asleep ? 0u
        : clamp((uint)ceil(travel / HAIR_SIM_SUBSTEP_TRAVEL), askedSubsteps, max(askedSubsteps, HAIR_SIM_MAX_SUBSTEPS));
    // Step S7: the members of a free tie project together in every substep (HairProjectFreeTies): every guide of a wave that
    // holds one takes the wave's most substeps.
    if (rod && WaveActiveAnyTrue(rig.freeMember))
    {
        const uint most = WaveActiveMax(substepCount);
        substepCount = substepCount != 0u ? most : 0u;
    }
    // Step S7: a sliding tie's slide (how far its point has moved along the ring's axis), kept in row 0's scratch0 between
    // frames, and the axis in the world.
    float slide = rig.sliding && !reset ? guidePoints[base].scratch0 : 0.0f;
    float3 rigAxis = float3(0.0f, -1.0f, 0.0f);
    float3 clampReaction = float3(0.0f, 0.0f, 0.0f);
    float tieWorst = 0.0f;
    if (rig.tiePoint != HAIR_INVALID_INDEX && rig.tiePoint < pointCount)
    {
        const float3 restTie = guideRest[restBase + rig.tiePoint].xyz;
        rigAxis = HairSafeNormalize(HairFollowRoot(follow, restTie + rig.axis) - HairFollowRoot(follow, restTie), rigAxis);
    }
    // (Step S10a: not const; a guarded part sets these for its own length, as the loop below does.)
    float substepSeconds = advance && substepCount != 0u
        ? sim.stepSeconds * (float)sim.stepCount / (float)substepCount
        : sim.stepSeconds / (float)max(sim.substeps, 1u);
    // The rod solver's drag is its groom's (GroomPhysicalMaterial::drag); the current solver's hair.sim's.
    const float drag = framed ? instance.drag : sim.damping;
    float dragShare = 1.0f - exp(-drag * substepSeconds);
    float3 gravityStep = sim.gravity * (substepSeconds * substepSeconds);
    float stretchCompliance = sim.stretchCompliance / (substepSeconds * substepSeconds);
    const float bendCompliance = sim.bendCompliance / (substepSeconds * substepSeconds); // the current solver's only
    // The shape pull: the frame's solver's, or the current solver's for an instance of the far tier (step S9).
    const float shapeCompliance = framed ? sim.shapeCompliance : sim.currentShapeCompliance;
    // The rod solver's: how far its rest state moves rest offsets and lengths (both scale with gravity), drag along the
    // strand at half the rate across it (a thin cylinder's, by slender-body theory), the share of the root's motion
    // each substep hands the points directly, and its material.
    const float forceScale = length(sim.gravity) / 9.81f;
    float alongDragShare = 1.0f - exp(-0.5f * drag * substepSeconds);
    float carried = substepCount != 0u ? (1.0f - saturate(sim.inertiaScale)) / (float)substepCount : 0.0f;
    RWStructuredBuffer<float4> simScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH];
    HairRodParameters rodParameters;
    rodParameters.bendCompliance = sim.rodBendCompliance > 0.0f ? sim.rodBendCompliance : instance.rodBendCompliance;
    rodParameters.twistRatio = max(instance.rodTwistRatio, 1.0e-3f);
    rodParameters.inverseStepSquared = 1.0f / (substepSeconds * substepSeconds);
    rodParameters.substepSeconds = substepSeconds;
    rodParameters.forceScale = (sim.testFlags & HAIR_SIM_TEST_PLAIN_REST) != 0u ? 0.0f : forceScale; // 0: no sag-free rest state
    rodParameters.scale = scale;
    rodParameters.margin = collisionMargin;
    // Step S6: the guide's own friction, the instance's times its rows' factor (HairGuideRodRest::friction, 0 meaning 1).
    const float frictionFactor = rodRests[restRow].friction > 0.0f ? rodRests[restRow].friction : 1.0f;
    const float staticFriction = instance.staticFriction * frictionFactor;
    const float kineticFriction = instance.kineticFriction * frictionFactor;
    rodParameters.staticFriction = staticFriction;
    rodParameters.kineticFriction = kineticFriction;
    // Static friction in the solve as well as after it: hair.sim rod_stick, off by default (HAIR_SIM_TEST_NO_STICK set: step S1's
    // friction after the solve only; docs/hair.md, "The rod solver").
    const bool stick = (sim.testFlags & HAIR_SIM_TEST_NO_STICK) == 0u;
    // Friction through the solve and the stretch passes (step S4e, hair.sim rod_friction_solve; with rod_stick).
    const bool frictionSolve = rod && stick && (sim.testFlags & HAIR_SIM_TEST_FRICTION_SOLVE) != 0u;
    rodParameters.frictionSolve = frictionSolve ? 1.0f : 0.0f;
    rodParameters.materialLength = restChords * scale / (float)max(pointCount - 1u, 1u);
    uint frictionSlides = 0u;
    uint stretchReleases = 0u;
    uint frictionOvershoots = 0u;
    // The trace's meta rows (step S4c; HAIR_SIM_TRACE_META in HairRuntimeGPUTypes.h): what a CPU replay needs to rebuild the
    // guide without its groom, as the trace starts.
    if (tracing && rod && traceCursor == 0u && substepCount != 0u)
    {
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META, float4(rodParameters.bendCompliance, rodParameters.twistRatio, rodParameters.forceScale, scale));
        HairTraceStore(simTrace, HAIR_SIM_TRACE_META + 1u, float4(sim.collisionMargin, staticFriction, kineticFriction, drag));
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
            HairTraceStore(simTrace, row, float4(guideRest[restBase + pointIndex].xyz, rest.stiffness));
            HairTraceStore(simTrace, row + 1u, float4(rest.bend, rest.tension));
            HairTraceStore(simTrace, row + 2u, float4(guidePoints[base + pointIndex].rigid, rest.twist));
        }
        simTrace[7] = HAIR_SIM_TRACE_HEADER_ROWS | (HAIR_SIM_TRACE_POINT_ROWS << 16u); // step S10a: the point rows above the header's
    }
    // The cosserat solver's: k~_bt (EI over rho A) from the bend compliance at 1 cm, its rest state for this frame, and
    // a velocity history that starts empty with the guide.
    const float cosseratBend = 1.0e-8f / max(rodParameters.bendCompliance, 1.0e-20f);
    if (cosserat && pointCount >= 3u && substepCount != 0u)
    {
        HairCosseratPrepareRest(simScratch, guideRest, restBase, base, pointCount, scale, forceScale, cosseratBend, sim.cosseratStretchRatio,
            (sim.cosseratFlags & HAIR_COSSERAT_FLAG_SAG_FREE) != 0u, follow.basis[2]);
    }
    if (cosserat && (reset || promoted || (instance.simFlags & HAIR_SIM_FLAG_SCRATCH_MOVED) != 0u))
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
    // Step S4d: the largest |strain| at any substep's end; stretch passes that raised the largest strain (with the bound or
    // the refinement's test), of them those the bound took shorter or left out; whether the frame refined.
    float substepStrainMax = 0.0f;
    uint stretchRaised = 0u;
    uint stretchShortened = 0u;
    uint stretchDiscarded = 0u;
    bool raisedThisFrame = false;
    const bool stretchBound = rod; // step S4d's bounded stretch correction: always, since step S4e
    // Whether a stretch pass measures the strain before and after itself: the bound.
    const bool stretchMeasure = stretchBound;
    // Step S10a, the guarded substep (hair.sim rod_guarded; HAIR_ROD_GUARD_* in HairRodShared.h has the scheme): the rod's,
    // in a frame that advances, and not for a wave holding a free tie (its members project together every substep, so they
    // take the same substeps). The frame is tickTotal ticks; a part is `ticks` of them starting at `tick`. Before each part
    // the guide's state is kept in its scratch rows (HairRodGuardSave), and a part taken back restores it.
    const bool guarded = rod && advance && substepCount != 0u && (sim.testFlags & HAIR_SIM_TEST_GUARDED) != 0u && !WaveActiveAnyTrue(rig.freeMember);
    const uint tickTotal = substepCount * HAIR_ROD_GUARD_TICKS;
    const float guardFrameSeconds = sim.stepSeconds * (float)sim.stepCount;
    uint tick = 0u;
    uint ticks = HAIR_ROD_GUARD_TICKS;
    float slideSaved = slide;
    float airTakenSaved = 0.0f;
    uint guardSubsteps = 0u;
    uint guardSplits = 0u;
    uint guardRetries = 0u;
    uint guardExtraPasses = 0u;
    uint guardCapped = 0u;
    bool guardFutile = false; // step S10e: a part of this frame started inside a collider (HairRodGuardMayHalve)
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
            slideSaved = slide;
            airTakenSaved = airTakenSteps;
        }
        const float time = guarded ? sim.time + guardFrameSeconds * ((float)tickEnd / (float)tickTotal) : sim.time + (float)(substep + 1u) * substepSeconds;
        const uint traceRow = tracing && traceCursor < traceCapacity
            ? HAIR_SIM_TRACE_HEADER_ROWS + traceCursor * pointCount * HAIR_SIM_TRACE_POINT_ROWS : HAIR_INVALID_INDEX;

        // The substep's poses (the pose path), and with them the colliders' (each kept as both of its ends, so the frame
        // share every reader lerps them by gives them exactly) and the motion of their material points.
        const float previousFrameShare = guarded ? (float)tick / (float)tickTotal : (float)substep / (float)substepCount;
        const HairRodPose headPose = HairRodPoseLerp(headStart, headEnd, frameShare);
        const HairRodPose bodyPose = HairRodPoseLerp(bodyStart, bodyEnd, frameShare);
        // Step S8a: the field's pose likewise (its own frame), kept in its motion: the origin at both ends, its turn and scale.
        if (fieldPosed)
        {
            const HairRodPose fieldPose = HairRodPoseLerp(fieldStart, fieldEnd, frameShare);
            colliderFrames[HAIR_COLLIDER_FRAME_FIELD].from = HairRodPoseLerp(fieldStart, fieldEnd, previousFrameShare);
            colliderFrames[HAIR_COLLIDER_FRAME_FIELD].to = fieldPose;
            colliderFrames[HAIR_COLLIDER_FRAME_FIELD].posed = 1u;
            motions[capsuleCount].a0 = fieldPose.translation;
            motions[capsuleCount].a1 = fieldPose.translation;
            motions[capsuleCount].b0 = fieldPose.translation;
            motions[capsuleCount].b1 = fieldPose.translation;
            motions[capsuleCount].rotation = float4(fieldPose.rotation.v, fieldPose.rotation.w);
            motions[capsuleCount].scale = fieldPose.scale;
        }
        if (headPosed || bodyPosed)
        {
            const HairRodPose headPrevious = HairRodPoseLerp(headStart, headEnd, previousFrameShare);
            const HairRodPose bodyPrevious = HairRodPoseLerp(bodyStart, bodyEnd, previousFrameShare);
            colliderFrames[HAIR_COLLIDER_FRAME_ENTITY].from = headPrevious;
            colliderFrames[HAIR_COLLIDER_FRAME_ENTITY].to = headPose;
            colliderFrames[HAIR_COLLIDER_FRAME_ENTITY].posed = headPosed ? 1u : 0u;
            // (Without a body entity the body's poses are the head's: its transform is the instance's.)
            colliderFrames[HAIR_COLLIDER_FRAME_BODY].from = bodyPrevious;
            colliderFrames[HAIR_COLLIDER_FRAME_BODY].to = bodyPose;
            colliderFrames[HAIR_COLLIDER_FRAME_BODY].posed = bodyPosed ? 1u : 0u;
            for (colliderIndex = 0u; colliderIndex < capsuleCount; ++colliderIndex)
            {
                const HairColliderGPU collider = colliders[instance.colliderBase + colliderIndex];
                const uint frameIndex = collider.frame == HAIR_COLLIDER_FRAME_BODY ? HAIR_COLLIDER_FRAME_BODY : HAIR_COLLIDER_FRAME_ENTITY;
                if (colliderFrames[frameIndex].posed != 0u)
                {
                    motions[colliderIndex].a0 = HairRodPoseApply(colliderFrames[frameIndex].to, collider.a);
                    motions[colliderIndex].b0 = HairRodPoseApply(colliderFrames[frameIndex].to, collider.b);
                    motions[colliderIndex].a1 = motions[colliderIndex].a0;
                    motions[colliderIndex].b1 = motions[colliderIndex].b0;
                }
            }
        }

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
            state.position = (headPosed ? HairRodPosePoint(headStart, headEnd, headPose, state.previousRigid + rootShift, state.rigid, frameShare)
                                        : lerp(state.previousRigid + rootShift, state.rigid, frameShare)) +
                (rig.sliding && pointIndex == rig.tiePoint ? rigAxis * slide : float3(0.0f, 0.0f, 0.0f));
            state.solverSeconds = substepSeconds;
            guidePoints[base + pointIndex] = state;
        }

        // 2r. The rod solver's integration: drag toward the air from the velocity relative to it, across and along the
        //     strand; gravity; the velocity clamp relative to the root's motion; and inertia scaling, which moves each
        //     point by a share of its rigid pose's motion over the substep without giving it that velocity.
        if (framed && advance)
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
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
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
            // Step S10a, the guard's forecast: a free point whose move this part differs from its parent's by more than
            // HAIR_ROD_GUARD_FORECAST of their rest edge halves the part (taken back before anything else ran).
            if (guarded && ticks > HAIR_ROD_GUARD_FORECAST_TICKS && HairRodGuardMayHalve(guardSplits + guardRetries, guardFutile, askedSubsteps) &&
                HairRodGuardForecastSplits(guidePoints, simScratch, base, pointCount))
            {
                HairRodGuardRestore(guidePoints, guideFrames, simScratch, base, pointCount);
                airTakenSteps = airTakenSaved;
                ticks /= 2u;
                ++guardSplits;
                continue;
            }
        }

        // 2. Integrate. A velocity is kept as the distance covered in a substep, of the length the point last took.
        for (pointIndex = 2u; pointIndex < pointCount && advance && !framed; ++pointIndex)
        {
            HairGuidePoint state = guidePoints[base + pointIndex];
            float3 step = state.solverSeconds > 0.0f
                ? (state.position - state.solverPrevious) * (substepSeconds / state.solverSeconds)
                : float3(0.0f, 0.0f, 0.0f);
            step += (HairAirVelocity(sim, airSource, state.position, time, frameShare) * substepSeconds - step) * dragShare;
            state.solverPrevious = state.position;
            state.solverSeconds = substepSeconds;
            state.position += step + gravityStep;
            guidePoints[base + pointIndex] = state;
        }

        // 3. Shape: toward the rigid pose at this substep, with a compliance that grows from the root to the tip. The
        //    rod solver's is optional: with its compliance at 0 it has none.
        for (pointIndex = 2u; pointIndex < pointCount && advance && (!framed || shapeCompliance > 0.0f); ++pointIndex)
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
            const float3 goal = headPosed ? HairRodPosePoint(headStart, headEnd, headPose, state.previousRigid + rootShift, state.rigid, frameShare)
                                          : lerp(state.previousRigid + rootShift, state.rigid, frameShare);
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
                        sim.cosseratStretchRatio, motions, colliderCount, frameShare, sim.collisionMargin, colliderFrames, substepCount, staticFriction,
                        kineticFriction, (iteration & 1u) != 0u, cosseratRoot);
                    continue;
                }
                HairCosseratPositions(guidePoints, simScratch, guideFrames, base, pointCount, rodParameters.inverseStepSquared, cosseratBend,
                    sim.cosseratStretchRatio, motions, colliderCount, frameShare, sim.collisionMargin, colliderFrames, substepCount, staticFriction,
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
                for (colliderIndex = 0u; colliderIndex < colliderCount; ++colliderIndex)
                {
                    const HairColliderMotion motion = motions[colliderIndex];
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
                        float3 tunnelA = lerp(motion.a0, motion.a1, previousShare);
                        float3 tunnelB = lerp(motion.b0, motion.b1, previousShare);
                        if (colliderFrames[motion.frame].posed != 0u)
                        {
                            const HairColliderGPU collider = colliders[instance.colliderBase + colliderIndex];
                            tunnelA = HairRodPoseApply(colliderFrames[motion.frame].from, collider.a);
                            tunnelB = HairRodPoseApply(colliderFrames[motion.frame].from, collider.b);
                        }
                        if (HairTunnelled(guidePoints[base + pointIndex].solverPrevious, integrated, tunnelA, tunnelB,
                            lerp(motion.a0, motion.a1, frameShare), lerp(motion.b0, motion.b1, frameShare), motion.radius))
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
                for (colliderIndex = 0u; colliderIndex < colliderCount && stick && held.w == 0.0f; ++colliderIndex)
                {
                    const HairColliderMotion motion = motions[colliderIndex];
                    float3 normal;
                    float3 surface;
                    float parameter;
                    if (HairColliderGap(motion, position, frameShare, collisionMargin, normal, surface, parameter) > HAIR_ROD_CONTACT_BAND)
                    {
                        continue;
                    }
                    const float3 relative = position - guidePoints[base + pointIndex].solverPrevious -
                        HairColliderSurfaceStep(colliderFrames[motion.frame], position, substepDivisor) -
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
                    follow, previousFollow, rodParameters, motions, colliderCount, frameShare, simTrace, traceRow, released,
                    solve + 1u == HAIR_ROD_CONTACT_SOLVES, substepAdmissions, frictionOvershoots, rig.pins, rig.clampFirst, rig.clampLast, clampReaction);
                if (releases == 0u)
                {
                    break;
                }
                contactReleases += releases;
                ++contactResolves;
                HairRodUndoSolve(guidePoints, simScratch, base, pointCount, released, frictionSolve);
            }
            contactAdmissions += substepAdmissions;
            // Step S7: a sliding tie. The pull on its clamp along the ring's axis (the solve's reaction there, per unit mass over the
            // substep) against the ring's grip, Coulomb's law in one dimension: past mu_s times the grip the point slides, by what
            // is left after mu_k times it over the mass past the tie (step S4e's static and kinetic friction, along the strand); at
            // most a segment either way.
            if (rig.sliding && advance && rig.tiePoint + 1u < pointCount)
            {
                const float segment = distance(guideRest[restBase + rig.tiePoint + 1u].xyz, guideRest[restBase + rig.tiePoint].xyz) * scale;
                const float grip = rig.grip / max(segment, 1.0e-6f) * substepSeconds * substepSeconds;
                const float along = dot(clampReaction, rigAxis);
                if (abs(along) > rig.staticFriction * grip)
                {
                    // What is left moves the hair past the tie, its mass the guide's points past it (unit masses).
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
        uint lastPass = cosserat ? sim.cosseratStretchPasses : HAIR_STRETCH_PASSES;
        float guardWorst = 0.0f; // step S10a: the largest |strain| after the last stretch pass
        for (uint pass = 0u; pass <= lastPass; ++pass)
        {
            for (pointIndex = 2u; pointIndex < pointCount && colliderCount != 0u; ++pointIndex)
            {
                if (HairRodBit(rig.pins, pointIndex))
                {
                    continue; // step S7: pins are not collided
                }
                HairGuidePoint state = guidePoints[base + pointIndex];
                bool moved = false;
                float3 contactNormal = float3(0.0f, 0.0f, 0.0f);
                uint contactCollider = 0u; // the collider of the contact (its frame, and a field's own deformation)
                for (colliderIndex = 0u; colliderIndex < colliderCount; ++colliderIndex)
                {
                    const HairColliderMotion motion = motions[colliderIndex];
                    float3 normal;
                    float3 surface;
                    float parameter;
                    const float gap = HairColliderGap(motion, state.position, frameShare, collisionMargin, normal, surface, parameter);
                    if (framed && gap <= HAIR_ROD_CONTACT_BAND && dot(contactNormal, contactNormal) == 0.0f)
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
                    const float3 colliderStep = motion.kind == HAIR_COLLIDER_KIND_FIELD
                        ? HairColliderSurfaceStep(colliderFrames[motion.frame], state.position, substepDivisor) + HairColliderDeformStep(motion, state.position, frameShare, substepDivisor)
                        : lerp(motion.a1 - motion.a0, motion.b1 - motion.b0, parameter) / substepDivisor;
                    const float3 relative = state.position - state.solverPrevious - colliderStep;
                    const float outward = dot(relative, normal);
                    const float3 kept = (relative - normal * outward) * (1.0f - sim.friction) + normal * max(outward, 0.0f);
                    state.solverPrevious = state.position - kept - colliderStep;
                }
                if (framed && advance && dot(contactNormal, contactNormal) > 0.0f && ((rod && pass == 0u) || pass == lastPass))
                {
                    const float3 surfaceStep = HairColliderSurfaceStep(colliderFrames[motions[contactCollider].frame], state.position, substepDivisor) +
                        HairColliderDeformStep(motions[contactCollider], state.position, frameShare, substepDivisor);
                    const float3 relative = state.position - state.solverPrevious - surfaceStep;
                    // (With friction through the solve a point the solve held or let slide has had its friction: step S4e.)
                    if (rod && pass == 0u && state.guideBlend > 0.0f && !(frictionSolve && HairRodBit(released.held, pointIndex) && !HairRodBit(released.a, pointIndex)))
                    {
                        // Coulomb friction against the material point of the collider under the point, bounded by the
                        // normal reaction so far (the projections and the solve), before the stretch solves: they share
                        // what it moves with the point's neighbours.
                        state.position += HairRodFrictionMove(relative, contactNormal, state.guideBlend, staticFriction, kineticFriction);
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
            // Step S7: the free ties, before each stretch pass (docs/hair.md, "Ties, bundles and braids (S7)": projected after the
            // last pass, containment was exact on the CPU but strain peaked at 16%; anchoring the tie points in the passes, 86%).
            if (rod)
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
                const float3 normal = HairSafeNormalize(delta, HairSafeNormalize(restDelta, follow.basis[2]));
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
            // Step S7: a guide with pins always takes the weighted path (its pins are anchors).
            const bool boundedPass = rod && stretchMeasure && (frictionSolve || strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE || (rig.pins.x | rig.pins.y) != 0u);
            for (constraint = pointCount - 2u; constraint >= 1u && !boundedPass; --constraint)
            {
                const HairGuidePoint lower = guidePoints[base + constraint];
                HairGuidePoint upper = guidePoints[base + constraint + 1u];
                const float3 normal = HairSafeNormalize(upper.position - lower.position,
                    HairSafeNormalize(upper.rigid - lower.rigid, follow.basis[2]));
                float multiplier;
                if (g_HairDragInSolve)
                {
                    // Stage 4 M1: the point's inverse mass in the back substitution (the bounded path's arithmetic).
                    const float upperWeight = HairRodSolveWeight(simScratch, base + constraint + 1u);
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
                    const float3 normal = HairSafeNormalize(upper.position - lower.position,
                        HairSafeNormalize(upper.rigid - lower.rigid, follow.basis[2]));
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
                for (uint attempt = 0u; attempt <= HAIR_ROD_STRETCH_BOUND_HALVINGS; ++attempt)
                {
                    // The largest strain with `trial` of the moves taken.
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
                    HairRodContactNormals(guidePoints[base + pointIndex].position, motions, colliderCount, frameShare, collisionMargin, normalA, normalB);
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
            if (guarded && pass + 1u >= HAIR_STRETCH_PASSES)
            {
                const float next = HairRodGuardStrain(guidePoints, base, pointCount, rig.pins);
                const bool progress = pass + 1u == HAIR_STRETCH_PASSES || next < guardWorst * HAIR_ROD_GUARD_PROGRESS;
                guardWorst = next;
                if (progress && next > HAIR_ROD_GUARD_TOLERANCE && pass + 1u < HAIR_STRETCH_PASSES + HAIR_ROD_GUARD_EXTRA_PASSES)
                {
                    lastPass = pass + 2u;
                    ++guardExtraPasses;
                }
            }
        }

        // Step S7: how far the free ties' members ended the substep past their radius (the passes after the last projection).
        if (rod)
        {
            tieWorst = max(tieWorst, HairProjectFreeTies(guidePoints, base, instance, rig, scale, false));
        }

        // The largest |strain| at the substep's end (step S4d: the frame's end hides what a substep's passes leave).
        if (rod)
        {
            const float endStrain = HairRodGuardStrain(guidePoints, base, pointCount, rig.pins);
            // Step S10a: a part that still ends above the tolerance is taken back whole and halved, down to one tick.
            if (guarded && endStrain > HAIR_ROD_GUARD_TOLERANCE)
            {
                // Step S10e: no halving once a part is seen to have started inside a collider (HAIR_ROD_GUARD_INSIDE).
                if (!guardFutile)
                {
                    guardFutile = HairRodGuardStartedInside(simScratch, base, motions, colliderCount, frameShare,
                        HAIR_ROD_GUARD_INSIDE + colliderTravel * ((float)ticks / (float)tickTotal));
                }
                if (ticks > 1u && HairRodGuardMayHalve(guardSplits + guardRetries, guardFutile, askedSubsteps))
                {
                    HairRodGuardRestore(guidePoints, guideFrames, simScratch, base, pointCount);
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
                    rodParameters, follow.basis[2], true, rig.pins);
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
                    float3 normal;
                    gap = min(gap, HairColliderGap(motion, state.position, frameShare, collisionMargin, normal, nearest, parameter));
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
    // Step S9: the far tier's current solver carries the frames onto where its segments now are (no twist), so the passes
    // that read them see live frames in every tier.
    if (!framed && keepsFrames && substepCount != 0u && pointCount >= 3u)
    {
        HairRodCarryFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, rootRotation, follow.basis[2]);
    }
    // Step S4f: a guide whose state is no longer finite (a solve that failed) starts again from its rest pose, at rest, and
    // is counted (HAIR_SIM_METRIC_NONFINITE_RESETS): one guide's failure no longer spreads into the frame's metrics.
    uint nonfiniteResets = 0u;
    if (framed && substepCount != 0u)
    {
        bool finite = true;
        for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
        {
            const float3 position = guidePoints[base + pointIndex].position;
            finite = finite && all(position == position) && all(abs(position) < 1.0e30f);
        }
        if (!finite)
        {
            for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
            {
                HairGuidePoint state = guidePoints[base + pointIndex];
                state.position = state.rigid;
                state.solverPrevious = state.rigid;
                state.solverSeconds = 0.0f;
                guidePoints[base + pointIndex] = state;
            }
            HairRodResetFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, rootRotation, follow.basis[2], 0u);
            HairRodResetFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, rootRotation, follow.basis[2], 1u);
            nonfiniteResets = 1u;
            slide = 0.0f;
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
    uint contactPoints = 0u; // points the last substep's contacts pushed on (a normal reaction), for the guide view
    HairGuidePoint lowerPoint = guidePoints[base + min(1u, pointCount - 1u)];
    for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
    {
        const HairGuidePoint state = guidePoints[base + pointIndex];
        const float restLength = distance(state.rigid, lowerPoint.rigid);
        // Step S7: a segment between pins is not measured (a sliding tie stretches it).
        const bool betweenPins = (pointIndex == 2u || HairRodBit(rig.pins, pointIndex - 1u)) && HairRodBit(rig.pins, pointIndex);
        const float strain = restLength > 1.0e-9f && !betweenPins ? distance(state.position, lowerPoint.position) / restLength - 1.0f : 0.0f;
        const float stretch = abs(strain);
        compressionMax = max(compressionMax, -strain);
        const uint bin = HAIR_SIM_METRIC_STRAIN_BIN(stretch);
        strainBins[bin >> 2u] += 1u << ((bin & 3u) * 8u);
        stretchMax = max(stretchMax, stretch);
        stretchSum += stretch;
        const float speed = state.solverSeconds > 0.0f ? distance(state.position, state.solverPrevious) / state.solverSeconds : 0.0f;
        speedMax = max(speedMax, speed);
        speedSum += speed;
        contactPoints += state.guideBlend > 0.0f ? 1u : 0u;
        deviationSum += distance(state.position, state.rigid);
        motion = max(motion, HairGuidePointMotion(state, rootMotion));
        for (colliderIndex = 0u; colliderIndex < colliderCount; ++colliderIndex)
        {
            float3 nearest;
            float parameter;
            if (motions[colliderIndex].kind == HAIR_COLLIDER_KIND_FIELD)
            {
                float3 normal;
                clearance = min(clearance, HairColliderGap(motions[colliderIndex], state.position, 1.0f, 0.0f, normal, nearest, parameter));
                continue;
            }
            clearance = min(clearance, HairCapsuleDistance(state.position, motions[colliderIndex].a1, motions[colliderIndex].b1,
                motions[colliderIndex].radius, nearest, parameter));
        }
        lowerPoint = state;
    }
    const uint metricBase = instanceIndex * HAIR_SIM_METRIC_COUNT;
    const float simulatedPoints = (float)max(pointCount, 3u) - 2.0f;
    // Step S7: the slide kept for the next frame, and the ties' metrics.
    if (rod && (instance.simFlags & HAIR_SIM_FLAG_RIG) != 0u)
    {
        guidePoints[base].scratch0 = slide;
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_TIE_CONTAINMENT], asuint(max(tieWorst, 0.0f)));
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_TIE_SLIDE], asuint(abs(slide)));
        if (rig.clampFirst != HAIR_INVALID_INDEX && substepCount != 0u && advance)
        {
            // The last substep's clamp reaction against the weight of the guide's points past the tie (unit masses).
            const float weight = (float)(pointCount - 1u - rig.tiePoint) * length(sim.gravity) * substepSeconds * substepSeconds;
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_TIE_LOAD], (uint)clamp(-clampReaction.y / HAIR_SIM_METRIC_TIE_UNIT + 0.5f, 0.0f, 4.0e6f));
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_TIE_WEIGHT], (uint)clamp(weight / HAIR_SIM_METRIC_TIE_UNIT + 0.5f, 0.0f, 4.0e6f));
        }
    }
    if (HAIR_GUIDE_DEBUG != HAIR_INVALID_INDEX)
    {
        // The guide view (step S4f): HAIR_GUIDE_METRIC_SPEED, _STRAIN, _CONTACT, _SUBSTEPS.
        RWStructuredBuffer<float4> guideDebug = ResourceDescriptorHeap[HAIR_GUIDE_DEBUG];
        guideDebug[instance.guideBase + rank] = float4(speedMax, max(substepStrainMax, stretchMax), (float)contactPoints, (float)(guarded ? guardSubsteps : substepCount));
    }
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
    if (gridPoints != 0u)
    {
        // The collective grid's change (step S5), summed over the guide's points (capped as the sums above are a guide).
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GRID_POINTS], gridPoints);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GRID_PIC_SUM], (uint)min(gridPicSum / HAIR_SIM_METRIC_SPEED_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GRID_PRESSURE_SUM],
            (uint)min(gridPressureSum / HAIR_SIM_METRIC_SPEED_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    }
    if (airPoints != 0u)
    {
        // Stage 4 M1: where the air reaches (the points a grid shields this frame) and the drag on inner and outer points.
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_POINTS], airPoints);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_FIELD_POINTS], fieldPoints); // stage 4 M2
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_AIR_RELATIVE_MAX], (uint)min(fieldRelativeMax * 1000.0f, 4.0e9f));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_TRANSMITTANCE_SUM], (uint)(airSum / HAIR_SIM_METRIC_AIR_UNIT + 0.5f));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_SQUARES_SUM], (uint)(airSquares / HAIR_SIM_METRIC_AIR_UNIT + 0.5f));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_LEEWARD_POINTS], leewardPoints);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_LEEWARD_SUM], (uint)(leewardSum / HAIR_SIM_METRIC_AIR_UNIT + 0.5f));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_INNER_POINTS], innerPoints);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_INNER_FORCE],
            (uint)min(innerForce / HAIR_SIM_METRIC_AIR_FORCE_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_OUTER_FORCE],
            (uint)min(outerForce / HAIR_SIM_METRIC_AIR_FORCE_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_TAKEN], (uint)(max(airTaken, 0.0f) / HAIR_SIM_METRIC_AIR_NEWTON_UNIT + 0.5f));
        const float frameSeconds = sim.stepSeconds * (float)sim.stepCount;
        if (porousAir && frameSeconds > 0.0f) // stage 4 M3
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_TAKEN_STEPS],
                asuint((int)clamp(airTakenSteps / frameSeconds / HAIR_SIM_METRIC_AIR_NEWTON_UNIT, -2.0e9f, 2.0e9f)));
        }
    }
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
    if (guarded)
    {
        // Step S10e: whether the next frame starts frustrated (HAIR_GUIDE_STATE_FRUSTRATED).
        const uint stored = guidePoints[base].guideState;
        guidePoints[base].guideState = guardFutile ? stored | HAIR_GUIDE_STATE_FRUSTRATED : stored & ~HAIR_GUIDE_STATE_FRUSTRATED;
    }
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SUBSTEPS_MAX], guarded ? guardSubsteps : substepCount);
    // Step S10g (measurement): the parts the wave's slowest guide attempted, once a wave; guides ending futile.
    {
        const uint waveParts = WaveActiveMax(guarded ? guardSubsteps + guardRetries : substepCount);
        if (WaveIsFirstLane())
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_WAVE_PARTS], waveParts);
        }
    }
    if (guarded && guardFutile)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_FUTILE], 1u);
    }
    if (guarded)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_SUBSTEPS], guardSubsteps);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_SPLITS], guardSplits);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_RETRIES], guardRetries);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_EXTRA_PASSES], guardExtraPasses);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_CAPPED], guardCapped);
    }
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
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SUBSTEP_STRAIN_MAX], asuint(substepStrainMax));
        if (frictionSolve)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_FRICTION_SLIDES], frictionSlides);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_RELEASES], stretchReleases);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_FRICTION_OVERSHOOTS], frictionOvershoots);
        }
        if (nonfiniteResets != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_NONFINITE_RESETS], nonfiniteResets);
        }
        if (stretchRaised != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_RAISED], stretchRaised);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_SHORTENED], stretchShortened);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_DISCARDED], stretchDiscarded);
        }
    }
    if (reset)
    {
        InterlockedAdd(metrics[metricBase + (keepShape ? HAIR_SIM_METRIC_RESUMED_GUIDES : HAIR_SIM_METRIC_RESET_GUIDES)], 1u);
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_LEVEL_GUIDES + min(binding.level, HAIR_MAX_GUIDE_LEVELS - 1u)], 1u);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SIMULATED_POINTS], pointCount);
    if (asleep || wasAsleep)
    {
        InterlockedAdd(metrics[metricBase + (asleep ? HAIR_SIM_METRIC_SLEEPING_GUIDES : HAIR_SIM_METRIC_WOKEN_GUIDES)], 1u);
    }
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

