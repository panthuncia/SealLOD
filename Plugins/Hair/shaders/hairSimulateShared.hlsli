#ifndef HAIR_SIMULATE_SHARED_HLSLI
#define HAIR_SIMULATE_SHARED_HLSLI

// Pieces of the simulate pass (hairSimulate.hlsl, which defines the root constants named here): the colliders as a guide meets
// them, the collective grid's gather, and step S11c's rest test (HairRestGuide), which finishes the frame of a guide asleep that
// stays asleep without the solver's frame and must decide it as that frame would.

#include "HairShaders/hairColliders.hlsli"

// A collider as a guide meets it (step S11d: one of its instance's list, HairInstanceGPU::colliderListBase, which the collider
// pass put in the world this frame). Its ends at the frame's start (a0, b0: with the guide's root shift when it follows the
// instance's own entity) and end (a1, b1), the poses of its transform at both (start, end) and its ends in mesh space (aLocal,
// bLocal). `posed`: the transform turns, and the collider takes the pose path at every substep (step S4d: HairRodPoseLerp at the
// substep's frame share, its ends carried by it; otherwise the chord between the two ends). A field (kind
// HAIR_COLLIDER_KIND_FIELD, row `field` of Hair.MeshColliders) is its mesh space: a0 and a1 its origin, the poses its turn and
// uniform scale.
struct HairColliderMotion
{
    float3 a0;
    float3 b0;
    float3 a1;
    float3 b1;
    float radius;
    uint kind;
    uint field;
    uint posed;
    HairRodPose start;
    HairRodPose end;
    float3 aLocal;
    float3 bLocal;
};

// What a thread group of the simulate pass (one instance's guides) keeps of its instance's colliders (HairLoadGroupColliders): each
// collider's motion, its swept box (xyz) with its travel (low w, metres; 0 unless it moved) and HAIR_GROUP_COLLIDER_* flags (high
// w). Every collider loop reads these by list slot through a guide's mask (no per-thread copies).
groupshared HairColliderMotion gs_HairColliders[HAIR_MAX_COLLIDERS_PER_INSTANCE];
groupshared float4 gs_HairColliderLow[HAIR_MAX_COLLIDERS_PER_INSTANCE];
groupshared float4 gs_HairColliderHigh[HAIR_MAX_COLLIDERS_PER_INSTANCE];
groupshared uint gs_HairColliderFlags; // the OR of every solid slot's flags

// The group's flags of a collider: HairColliderStateGPU's (HAIR_COLLIDER_STATE_*) and these.
#define HAIR_GROUP_COLLIDER_OWN 16u        // it follows the instance's own entity (HAIR_COLLIDER_LIST_OWN): it takes the guide's root shift
#define HAIR_GROUP_COLLIDER_TELEPORTED 32u // placed this frame, not swept (HAIR_SIM_COLLIDER_TELEPORT; never an own collider)
// A collider that moved, turned or was placed this frame: what wakes a guide whose broad phase keeps it.
#define HAIR_GROUP_COLLIDER_DISTURBING (HAIR_COLLIDER_STATE_MOVED | HAIR_COLLIDER_STATE_POSED | HAIR_GROUP_COLLIDER_TELEPORTED)

// The guide's root shift (the root's position at the frame's start less its previous rigid pose; set by the solver's frame): the
// instance's own colliders start the frame there too.
static float3 g_HairColliderShift = float3(0.0f, 0.0f, 0.0f);
static float g_HairColliderShiftLength = 0.0f; // its length (step S12b)

// Step S17h, lanes per guide (docs/hair.md, "The fast solver"): the fast solver's kernel (HAIR_SIM_FAST_KERNEL) gives each guide
// g_FastLanes (1, 2, 4 .. 16; the CPU's choice, HairSimGroup::count's high bits) consecutive lanes of a wave. They run the guide's
// serial work alike (the same values: their writes agree) and share its per-point loops: lane g_FastSub takes points 2 + g_FastSub,
// + g_FastLanes, ... (the integration: a run of consecutive points from the tip). HAIR_SIM_LANE_SYNC after such a loop makes its
// writes seen by the guide's other lanes before they read them. Only the guide's first lane (HAIR_LANE_LEAD) counts metrics.
// Every other kernel has one lane a guide: the macros are constants and its code is unchanged.
#ifdef HAIR_SIM_FAST_KERNEL
static uint g_FastLanes = 1u;
static uint g_FastSub = 0u;
#define HAIR_SIM_LANE_FIRST g_FastSub
#define HAIR_SIM_LANE_STRIDE g_FastLanes
#define HAIR_LANE_LEAD (g_FastSub == 0u)
#define HAIR_SIM_LANE_SYNC() DeviceMemoryBarrier()
// The sum, the largest and the smallest of a value over the guide's lanes (all active), in lane order.
float HairLaneSum(float v)
{
    const uint first = WaveGetLaneIndex() & ~(g_FastLanes - 1u);
    float sum = 0.0f;
    for (uint s = 0u; s < g_FastLanes; ++s)
    {
        sum += WaveReadLaneAt(v, first + s);
    }
    return sum;
}
uint HairLaneSumU(uint v)
{
    const uint first = WaveGetLaneIndex() & ~(g_FastLanes - 1u);
    uint sum = 0u;
    for (uint s = 0u; s < g_FastLanes; ++s)
    {
        sum += WaveReadLaneAt(v, first + s);
    }
    return sum;
}
float HairLaneMax(float v)
{
    const uint first = WaveGetLaneIndex() & ~(g_FastLanes - 1u);
    float m = v;
    for (uint s = 0u; s < g_FastLanes; ++s)
    {
        m = max(m, WaveReadLaneAt(v, first + s));
    }
    return m;
}
float HairLaneMin(float v)
{
    const uint first = WaveGetLaneIndex() & ~(g_FastLanes - 1u);
    float m = v;
    for (uint s = 0u; s < g_FastLanes; ++s)
    {
        m = min(m, WaveReadLaneAt(v, first + s));
    }
    return m;
}
#else
#define HAIR_SIM_LANE_FIRST 0u
#define HAIR_SIM_LANE_STRIDE 1u
#define HAIR_LANE_LEAD true
#define HAIR_SIM_LANE_SYNC()
#endif

uint HairGroupColliderFlags(uint slot)
{
    return asuint(gs_HairColliderHigh[slot].w);
}

// Every thread of a group calls this first, before any returns (it ends at a barrier): the instance's colliders into groupshared
// memory, one thread a collider. Step S10e's teleport rule is applied here for colliders that do not follow the instance's own
// entity: one whose transform's origin went further than the substeps can follow (HAIR_SIM_COLLIDER_TELEPORT) is placed where it
// is (both ends at the frame's end, its box there, only a field's own skinning left of its travel).
void HairLoadGroupColliders(HairInstanceGPU instance, uint groupIndex)
{
    if (groupIndex == 0u)
    {
        gs_HairColliderFlags = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    const uint count = min(instance.colliderListCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    if (groupIndex < count)
    {
        StructuredBuffer<uint> lists = ResourceDescriptorHeap[HAIR_COLLIDER_LISTS];
        StructuredBuffer<HairColliderStateGPU> states = ResourceDescriptorHeap[HAIR_COLLIDERS];
        const uint entry = lists[instance.colliderListBase + groupIndex];
        const HairColliderStateGPU state = states[entry & HAIR_COLLIDER_LIST_ROW];
        const bool own = (entry & HAIR_COLLIDER_LIST_OWN) != 0u;
        HairColliderMotion motion;
        motion.a0 = state.a0;
        motion.b0 = state.b0;
        motion.a1 = state.a1;
        motion.b1 = state.b1;
        motion.radius = state.radius;
        motion.kind = state.kind;
        motion.field = state.field;
        motion.posed = (state.flags & HAIR_COLLIDER_STATE_POSED) != 0u ? 1u : 0u;
        motion.start = HairColliderStartPose(state);
        motion.end = HairColliderEndPose(state);
        motion.aLocal = state.aLocal;
        motion.bLocal = state.bLocal;
        uint flags = state.flags | (own ? HAIR_GROUP_COLLIDER_OWN : 0u);
        float3 low = state.sweptLow;
        float3 high = state.sweptHigh;
        float travel = state.travel;
        // (Step S11e: and a cover's collider through its equip: a helmet put on at once is placed on the head, not swept down through
        // the hair from where it was; the hair it lands on is the cover's to pin.)
        if (!own && (state.teleport > HAIR_SIM_COLLIDER_TELEPORT || (groupIndex == instance.coverSlot && (instance.coverFlags & HAIR_COVER_EQUIP) != 0u)))
        {
            motion.a0 = motion.a1;
            motion.b0 = motion.b1;
            motion.start = motion.end;
            motion.posed = 0u;
            travel = state.skinTravel;
            flags = (flags & ~(HAIR_COLLIDER_STATE_MOVED | HAIR_COLLIDER_STATE_POSED)) | HAIR_GROUP_COLLIDER_TELEPORTED |
                (travel != 0.0f ? HAIR_COLLIDER_STATE_MOVED : 0u);
            if (state.kind == HAIR_COLLIDER_KIND_FIELD)
            {
                StructuredBuffer<HairMeshColliderGPU> meshColliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
                const HairMeshColliderGPU field = meshColliders[state.field];
                const float3 extent = float3(field.resolutionX, field.resolutionY, field.resolutionZ) * field.voxel;
                low = float3(1.0e30f, 1.0e30f, 1.0e30f);
                high = -low;
                for (uint corner = 0u; corner < 8u; ++corner)
                {
                    const float3 p = HairRodPoseApply(motion.end, field.origin + extent * float3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u));
                    low = min(low, p);
                    high = max(high, p);
                }
            }
            else
            {
                low = min(motion.a1, motion.b1) - motion.radius;
                high = max(motion.a1, motion.b1) + motion.radius;
            }
        }
        gs_HairColliders[groupIndex] = motion;
        gs_HairColliderLow[groupIndex] = float4(low, travel);
        gs_HairColliderHigh[groupIndex] = float4(high, asfloat(flags));
        if ((flags & HAIR_COLLIDER_STATE_READY) != 0u)
        {
            InterlockedOr(gs_HairColliderFlags, flags);
        }
    }
    GroupMemoryBarrierWithGroupSync();
}

// The group's collider in list slot `slot` as this thread's guide meets it (with its root shift when it is an own collider).
HairColliderMotion HairColliderOf(uint slot)
{
    HairColliderMotion motion = gs_HairColliders[slot];
    if ((HairGroupColliderFlags(slot) & HAIR_GROUP_COLLIDER_OWN) != 0u)
    {
        motion.a0 += g_HairColliderShift;
        motion.b0 += g_HairColliderShift;
        motion.start.translation += g_HairColliderShift;
    }
    return motion;
}

// Step S12b: whether point `x` lies so far outside a slot's swept box (the collider pass's, holding the collider at every pose of the
// frame; an own collider's grown by the guide's root shift, as the broad phase grows it) that its gap at any frame share is above
// `reach` with HAIR_SIM_BROAD_SLACK to spare. A contact test that acts only on a gap within `reach` then leaves the collider alone
// whatever its gap, so it need not be worked out: the loops skip it, with the same results.
bool HairColliderFar(uint slot, float3 x, float reach)
{
    const float grow = reach + HAIR_SIM_BROAD_SLACK + ((HairGroupColliderFlags(slot) & HAIR_GROUP_COLLIDER_OWN) != 0u ? g_HairColliderShiftLength : 0.0f);
    return any(x < gs_HairColliderLow[slot].xyz - grow) || any(x > gs_HairColliderHigh[slot].xyz + grow);
}

// The mask of the group's colliders that take part in contacts (capsules, solid fields that hold their cells).
uint HairSolidColliderMask(HairInstanceGPU instance)
{
    uint mask = 0u;
    for (uint c = 0u; c < min(instance.colliderListCount, HAIR_MAX_COLLIDERS_PER_INSTANCE); ++c)
    {
        mask |= (HairGroupColliderFlags(c) & HAIR_COLLIDER_STATE_READY) != 0u ? 1u << c : 0u;
    }
    return mask;
}

// A capsule's ends at a frame share: on the pose path when its transform turns, else on the chord.
void HairColliderEnds(HairColliderMotion motion, float frameShare, out float3 a, out float3 b)
{
    if (motion.posed != 0u)
    {
        const HairRodPose pose = HairRodPoseLerp(motion.start, motion.end, frameShare);
        a = HairRodPoseApply(pose, motion.aLocal);
        b = HairRodPoseApply(pose, motion.bLocal);
    }
    else
    {
        a = lerp(motion.a0, motion.a1, frameShare);
        b = lerp(motion.b0, motion.b1, frameShare);
    }
}

// A field's mesh space at a frame share: on the pose path when it turns, else its origin on the chord, turned and scaled as at the end.
HairRodPose HairColliderFieldPose(HairColliderMotion motion, float frameShare)
{
    if (motion.posed != 0u)
    {
        return HairRodPoseLerp(motion.start, motion.end, frameShare);
    }
    HairRodPose pose = motion.end;
    pose.translation = lerp(motion.a0, motion.a1, frameShare);
    return pose;
}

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
        const HairRodPose pose = HairColliderFieldPose(motion, frameShare);
        const float4 rotation = float4(pose.rotation.v, pose.rotation.w);
        const float3 local = HairColliderRotate(float4(-rotation.xyz, rotation.w), x - pose.translation) / pose.scale;
        float3 gradient;
        uint cell;
        const HairMeshColliderGPU field = meshColliders[motion.field];
        const float d = HairMeshFieldDistance(field, local, frameShare, gradient, cell);
        normal = HairSafeNormalize(HairColliderRotate(rotation, gradient), float3(0.0f, 1.0f, 0.0f));
        const float gap = d >= HAIR_MESH_FAR ? HAIR_MESH_FAR : d * pose.scale - extra;
        if (gap >= HAIR_MESH_FAR || gap > 1.0e-3f)
        {
            surface = gap >= HAIR_MESH_FAR ? x : x - normal * gap; // (no caller moves a point this far from the surface onto it)
            return gap;
        }
        // The point on the grown surface: Newton steps along the gradient (a trilinear field's gradient is shorter than 1 in
        // creases and near thin parts, where one step of the gap would leave a point inside), at most three, each at most
        // twice the gap.
        float3 s = local;
        float sd = d - extra / pose.scale;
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
            sd = HairMeshFieldDistance(field, s, frameShare, sg, ignored) - extra / pose.scale;
        }
        surface = pose.translation + HairColliderRotate(rotation, s * pose.scale);
        return gap;
    }
    float3 nearest;
    float3 a;
    float3 b;
    HairColliderEnds(motion, frameShare, a, b);
    const float radius = motion.radius + extra;
    const float gap = HairCapsuleDistance(x, a, b, radius, nearest, parameter);
    normal = HairSafeNormalize(x - nearest, float3(0.0f, 1.0f, 0.0f));
    surface = nearest + normal * radius;
    return gap;
}

// The gap to the group's collider in list slot `slot` (HairColliderGap of HairColliderOf).
float HairSlotGap(uint slot, float3 x, float frameShare, float extra, out float3 normal, out float3 surface, out float parameter)
{
    return HairColliderGap(HairColliderOf(slot), x, frameShare, extra, normal, surface, parameter);
}

// How far the material point of a collider under `position` moves in one substep (its transform's motion; a field's own
// skinning is HairColliderDeformStep): along the pose path from the last substep's frame share to this one's when it turns, else
// the frame's translation over `substepDivisor` substeps.
float3 HairColliderSurfaceStep(HairColliderMotion motion, float3 position, float previousShare, float frameShare, float substepDivisor)
{
    if (motion.posed != 0u)
    {
        const HairRodPose from = HairRodPoseLerp(motion.start, motion.end, previousShare);
        const HairRodPose to = HairRodPoseLerp(motion.start, motion.end, frameShare);
        return position - HairRodPoseCarry(to, from, position); // where the substep's pose path took it from
    }
    return (motion.end.translation - motion.start.translation) / substepDivisor;
}

// Step S11b: how far a guide's points could move this frame (`seconds`) besides where they start and their rigid pose ends: twice
// the fastest point's speed and the change of velocity the air (its speed, at most `relax` of the way) and gravity can give, plus
// the margin and HAIR_SIM_BROAD_SLACK.
float HairBroadGrow(HairSimFrameGPU sim, HairAirSource airSource, float3 root, float seconds, float relax, float fieldRelativeMax, float fastest,
    float margin)
{
    const float wind = airSource.procedural ? 2.0f * length(HairAirVelocity(sim, airSource, root, sim.time + seconds, 1.0f))
                                            : length(sim.wind) * (1.0f + abs(sim.gustAmplitude));
    const float velocityChange = (wind + fieldRelativeMax + fastest) * relax + length(sim.gravity) * seconds;
    return 2.0f * (fastest + velocityChange) * seconds + margin + HAIR_SIM_BROAD_SLACK;
}

// Step S12b: a grid cell's base corner packed in a uint, ten bits an axis, each clamped to [-511, 511]: two cells within one of each
// other on an axis stay within one after the clamp, so a test on the packed cells never leaves out a neighbour.
uint HairGridPackCell(int3 cell)
{
    const uint3 biased = (uint3)(clamp(cell, -511, 511) + 512);
    return biased.x | (biased.y << 10u) | (biased.z << 20u);
}

int3 HairGridUnpackCell(uint key)
{
    return int3((int)(key & 1023u), (int)((key >> 10u) & 1023u), (int)((key >> 20u) & 1023u)) - 512;
}

// The collective grid (step S5; the grid pass filled it this frame from the rows as they are now, before this pass): each point's
// velocity changes once, before the substeps, by the PIC share of the other guides' velocity in its cells and the pressure's push
// out of cells denser than the threshold. The guide's own amounts are worked out again from the same rows and left out, so a guide
// alone in its cells is not changed; a group moving as one has nothing to exchange. The change goes into the velocity the
// integration takes (solverPrevious) when `apply`; the rows are not otherwise moved. Without `apply` (step S11c's rest test)
// nothing is written, and `fastest` takes each simulated point's speed as the solver's frame reads it after the change.
void HairGridGather(RWStructuredBuffer<HairGuidePoint> guidePoints, StructuredBuffer<float4> guideRest, StructuredBuffer<uint> grid,
    HairInstanceGPU instance, HairGridStateGPU gridState, HairSimFrameGPU sim, float3 reference, uint base, uint restBase, uint pointCount,
    bool apply, inout float gridPicSum, inout float gridPressureSum, inout float fastest)
{
    const float threshold = sim.gridThreshold * (float)gridState.restMassMax;
    const float substepSeconds = guidePoints[base + 2u].solverSeconds;
    float3 change[HAIR_MAX_GUIDE_SEGMENTS + 1u];
    // Step S12b: each point's cell, packed (HairGridPackCell), so that the pass over the guide's own amounts below visits only the
    // points whose cells are next to a point's (the same amounts: the others add nothing).
    uint cellKeys[HAIR_MAX_GUIDE_SEGMENTS + 1u];
    uint j;
    // Step S17h: a guide whose every point is still, with the reference velocity zero and no pressure, has no own momentum and its
    // own mass multiplies a zero velocity (HairGridGatherStill's argument): its own amounts change nothing, so the pass over them is
    // skipped (the same result; a sleeping guide that takes the solver's frame, a rig's or one in a local air field, paid O(n^2)).
    bool still = all(reference == 0.0f) && !(sim.gridPressureStep > 0.0f);
    for (j = 0u; j < pointCount; ++j)
    {
        const HairGuidePoint keyed = guidePoints[base + j];
        cellKeys[j] = HairGridPackCell(HairGridPlaceOf(keyed.position, gridState.origin, instance.gridVoxel).base);
        still = still && all(keyed.position == keyed.solverPrevious);
    }
    // (Step S17h: the guide's lanes share its points, HAIR_SIM_LANE_FIRST and _STRIDE.)
    for (j = 2u + HAIR_SIM_LANE_FIRST; j < pointCount; j += HAIR_SIM_LANE_STRIDE)
    {
        const HairGuidePoint state = guidePoints[base + j];
        const HairGridPlace place = HairGridPlaceOf(state.position, gridState.origin, instance.gridVoxel);
        const float3 velocity = HairGridPointVelocity(state, substepSeconds, reference);
        const int3 cellAt = HairGridUnpackCell(cellKeys[j]);
        // The guide's own amounts in this point's eight cells.
        int4 own[8];
        uint corner;
        for (corner = 0u; corner < 8u; ++corner)
        {
            own[corner] = int4(0, 0, 0, 0);
        }
        for (uint k = 0u; k < pointCount && !still; ++k)
        {
            if (any(abs(HairGridUnpackCell(cellKeys[k]) - cellAt) > 1))
            {
                continue; // (step S12b: as the offset test below)
            }
            const HairGuidePoint other = guidePoints[base + k];
            const HairGridPlace otherPlace = HairGridPlaceOf(other.position, gridState.origin, instance.gridVoxel);
            const int3 offset = otherPlace.base - place.base;
            if (any(abs(offset) > 1))
            {
                continue;
            }
            const float massUnits = guideRest[restBase + k].w * instance.gridMassScale;
            const float3 otherVelocity = HairGridPointVelocity(other, substepSeconds, reference);
            // Step S17h: by this point's corner, the other's corner that lands on it (a constant index, so `own` stays in registers;
            // it was indexed by the other's corner, which put it in local memory). Integer sums: the same amounts.
            [unroll]
            for (corner = 0u; corner < 8u; ++corner)
            {
                const int3 from = int3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u) - offset;
                if (any(from < 0) || any(from > 1))
                {
                    continue;
                }
                const uint otherCorner = (uint)from.x + 2u * (uint)from.y + 4u * (uint)from.z;
                if (HairGridCornerCell(otherPlace.base.x, otherPlace.base.y, otherPlace.base.z, otherCorner, instance.gridResolution) == HAIR_INVALID_INDEX)
                {
                    continue;
                }
                own[corner] += HairGridCornerAmounts(otherPlace, otherCorner, massUnits, otherVelocity);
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
    HAIR_SIM_LANE_SYNC();
    for (j = 2u + HAIR_SIM_LANE_FIRST; j < pointCount; j += HAIR_SIM_LANE_STRIDE)
    {
        if (apply)
        {
            if (any(change[j] != 0.0f))
            {
                guidePoints[base + j].solverPrevious -= change[j] * substepSeconds;
            }
        }
        else
        {
            const HairGuidePoint state = guidePoints[base + j];
            float3 previous = state.solverPrevious;
            if (any(change[j] != 0.0f))
            {
                previous -= change[j] * substepSeconds;
            }
            if (state.solverSeconds > 0.0f)
            {
                fastest = max(fastest, distance(state.position, previous) / state.solverSeconds);
            }
        }
    }
#ifdef HAIR_SIM_FAST_KERNEL
    // (Step S17h: over the guide's lanes; the callers start them at 0.)
    HAIR_SIM_LANE_SYNC();
    gridPicSum = HairLaneSum(gridPicSum);
    gridPressureSum = HairLaneSum(gridPressureSum);
    fastest = HairLaneMax(fastest);
#endif
}

// The rest test leaves a guide asleep only with its fastest point and the grid's change this far under the sleep speed: nearer,
// the solver's frame decides (the two inlined copies of the arithmetic need not round alike).
#define HAIR_REST_MARGIN 0.99f

// HairGridGather's measure (`apply` false) for a guide whose every point is still (position = solverPrevious), with the instance's
// reference velocity zero and no pressure (gridPressureStep 0): its own amounts' momentum is then zero and its velocity too, so a
// point's PIC term is w P / M of its cells' totals and needs neither the O(n^2) pass over its own amounts nor their mass (which
// the full gather multiplies by the zero velocity). The same terms, so the same result.
void HairGridGatherStill(RWStructuredBuffer<HairGuidePoint> guidePoints, StructuredBuffer<uint> grid, HairInstanceGPU instance,
    HairGridStateGPU gridState, HairSimFrameGPU sim, float3 reference, uint base, uint pointCount, inout float gridPicSum, inout float fastest)
{
    const float substepSeconds = guidePoints[base + 2u].solverSeconds;
    for (uint j = 2u; j < pointCount; ++j)
    {
        const HairGuidePoint state = guidePoints[base + j];
        const HairGridPlace place = HairGridPlaceOf(state.position, gridState.origin, instance.gridVoxel);
        const float3 velocity = HairGridPointVelocity(state, substepSeconds, reference);
        float3 pic = float3(0.0f, 0.0f, 0.0f);
        for (uint corner = 0u; corner < 8u; ++corner)
        {
            const uint cell = HairGridCornerCell(place.base.x, place.base.y, place.base.z, corner, instance.gridResolution);
            if (cell == HAIR_INVALID_INDEX)
            {
                continue;
            }
            const uint row = (instance.gridCellBase + cell) * HAIR_GRID_CHANNELS;
            const int totalMass = asint(grid[row + HAIR_GRID_MASS]);
            const int3 momentum = int3(asint(grid[row + HAIR_GRID_MOMENTUM]), asint(grid[row + HAIR_GRID_MOMENTUM + 1u]), asint(grid[row + HAIR_GRID_MOMENTUM + 2u]));
            const float weight = HairVolumeCornerWeight(place.fraction.x, place.fraction.y, place.fraction.z, corner);
            pic += float3(HairGridPicTerm(weight, momentum.x, totalMass, totalMass, velocity.x), HairGridPicTerm(weight, momentum.y, totalMass, totalMass, velocity.y),
                HairGridPicTerm(weight, momentum.z, totalMass, totalMass, velocity.z));
        }
        pic *= sim.gridPicShare;
        if ((sim.gridFlags & HAIR_SIM_GRID_SKIP_HELD) != 0u && state.guideBlend > 0.0f)
        {
            pic = float3(0.0f, 0.0f, 0.0f);
        }
        const float3 change = substepSeconds > 0.0f ? pic : float3(0.0f, 0.0f, 0.0f);
        gridPicSum += length(pic);
        float3 previous = state.solverPrevious;
        if (any(change != 0.0f))
        {
            previous -= change * substepSeconds;
        }
        if (state.solverSeconds > 0.0f)
        {
            fastest = max(fastest, distance(state.position, previous) / state.solverSeconds);
        }
    }
}

// Step S11c, the rest test (docs/hair.md, "Simulation"; hair.sim dispatch "inline"): whether the guide (instance, rank) needs the
// solver's frame. The pass's threads take it first; before it, a sleeping guide went through the whole frame's setup (the grid's
// O(n^2) gather, the colliders, the metrics) inside the solver's code, about 0.65 ms on a resting 4,096-guide groom.
// False: the guide is not simulated, or it was asleep and certainly stays asleep (nothing moved: its root, its entity, its
// colliders and field; no control, air or blend; its fastest point and the grid's change under the sleep speed by
// HAIR_REST_MARGIN), and this did what the solver's frame would have done to it: the rigid poses, the frames carried, the stamp
// and quiet steps, the frame's metrics (keep in step with HairSimulate's point loop, sleep decision and metrics). True: the
// solver's frame takes the guide (and decides its sleep exactly as before); nothing was written. Step S17h: a rig's guides (their sleep
// and free ties are a wave's) stay asleep here only all together: when every simulated guide of the wave would; otherwise all take the
// solver's frame (before, a rig always took it: its sleeping guides' frame start, the grid's O(n^2) gather above all, was ~2 ms a frame
// for the braid's three long rods). Step S17c: `fast`, the fast solver's kernel (a literal at the call): it needs no scratch rows, and
// carries frames only for an instance whose rows keep them (HAIR_SIM_FLAG_ROD).
bool HairRestGuide(uint instanceIndex, uint rank, bool fast)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    const HairInstanceGPU instance = instances[instanceIndex];
    if ((instance.simFlags & HAIR_SIM_FLAG_ENABLED) == 0u || instance.guidePointBase == HAIR_INVALID_INDEX || rank >= instance.guideCount)
    {
        return false;
    }
    StructuredBuffer<HairGuideBinding> guideBindings = ResourceDescriptorHeap[HAIR_GUIDE_BINDINGS];
    StructuredBuffer<HairGuidePointRange> guidePointRanges = ResourceDescriptorHeap[HAIR_GUIDE_POINT_RANGES];
    RWStructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    const HairGuideBinding binding = guideBindings[instance.guideBase + rank];
    const HairGuidePointRange range = guidePointRanges[instance.guideBase + rank];
    const uint pointCount = range.count;
    const uint base = instance.guidePointBase + range.offset;
    if (!fast && instance.simScratchBase == HAIR_INVALID_INDEX)
    {
        return false; // the rod's simulate pass does nothing without its scratch rows
    }
    const bool wanted = HairGuideIsSimulated(instance, binding);
    const bool instanceReset = (instance.simFlags & HAIR_SIM_FLAG_RESET) != 0u;
    const uint storedState = guidePoints[base].guideState;
    if (!wanted && (storedState & HAIR_GUIDE_STATE_SIMULATED) == 0u)
    {
        if (instanceReset)
        {
            guidePoints[base].guideState = 0u;
        }
        return false;
    }
    const bool rig = (instance.simFlags & HAIR_SIM_FLAG_RIG) != 0u;
    const uint waveGuides = WaveActiveCountBits(true); // (step S17h: the wave's simulated guides, for a rig's decision below)

    // Anything that could wake the guide, start or end a blend, or that the solver's frame measures otherwise: the solver's frame.
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    const HairSimFrameGPU sim = simFrame[0];
    const uint sleepSteps = sim.sleepControl & HAIR_SIM_SLEEP_STEPS_MASK;
    const uint asleepState = HAIR_GUIDE_STATE_SIMULATED | HAIR_GUIDE_STATE_ASLEEP;
    const bool physicalDrag = sim.dragModel == HAIR_DRAG_MODEL_PHYSICAL;
    const bool airRows = physicalDrag && (sim.airShieldScale > 0.0f || (sim.airFlags & HAIR_SIM_AIR_DRAG_IN_SOLVE) != 0u ||
        ((instance.airFieldFlags & HAIR_AIR_FIELD_LIVE) != 0u && instance.airFieldWeight > 0.0f));
    if (!wanted || instanceReset || (storedState & (asleepState | HAIR_GUIDE_STATE_PROMOTING | HAIR_GUIDE_STATE_DEMOTING)) != asleepState ||
        (instance.simFlags & (HAIR_SIM_FLAG_NO_SLEEP | HAIR_SIM_FLAG_TIER_ENTER)) != 0u ||
        pointCount < 3u || pointCount > HAIR_MAX_GUIDE_SEGMENTS + 1u || !(sim.sleepSpeed > 0.0f) || sleepSteps == 0u ||
        (sim.sleepControl & (HAIR_SIM_SLEEP_WAKE_ALL | HAIR_SIM_SLEEP_GUSTY)) != 0u || sim.traceMode != HAIR_SIM_TRACE_MODE_OFF ||
        HAIR_GUIDE_DEBUG != HAIR_INVALID_INDEX || airRows)
    {
        return true;
    }
    if (HairMakeAirSource(sim, HAIR_WIND_FRAME, instanceIndex).procedural)
    {
        return true; // the ProceduralWind field may change in any frame
    }
    if ((instance.coverFlags & (HAIR_COVER_EQUIP | HAIR_COVER_RELEASE)) != 0u)
    {
        return true; // step S11e: a cover's equip or release changes its pins and moves them
    }

    // The root's frames, as the solver's frame does; a teleport restarts the guide.
    StructuredBuffer<uint> guideStrandIndices = ResourceDescriptorHeap[HAIR_GUIDE_STRAND_INDICES];
    StructuredBuffer<HairRootBinding> rootBindings = ResourceDescriptorHeap[HAIR_ROOT_BINDINGS];
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
    const uint strandRow = guideStrandIndices[instance.guideBase + rank];
    const HairRootBinding rootBinding = rootBindings[instance.strandBase + strandRow];
    const PerObjectBuffer object = HairSimPreviousModel(perObject[instance.perObjectIndex], simPrevious[instanceIndex]);
    const HairRootFramePair rootFrame = HairMakeRootFramePair(instance, rootBinding, object, sim.frameNumber);
    const float scale = HairModelScale(object.model);
    const HairRootFollow follow = HairMakeRootFollow(rootBinding, rootFrame.current, scale);
    const HairRootFollow previousFollow = HairMakeRootFollow(rootBinding, rootFrame.previous, HairModelScale(object.prevModel));
    if (distance(rootFrame.current.position, rootFrame.previous.position) > sim.teleportDistance)
    {
        return true;
    }

    // The instance's own transform and its attach bone's still (bitwise: step S11a's HairTransformMoved): its roots and its own
    // colliders do not move. (Step S11d: other colliders are tested below by their moved flags, against the guide's box.)
    float4x4 colliderTransform = object.model;
    float4x4 previousColliderTransform = object.prevModel;
    if (instance.skinningInstanceSlot != HAIR_INVALID_INDEX && instance.attachBone != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<SkinningInstanceGPUInfo> infos =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
        StructuredBuffer<HairRootSkinMatrix> bones = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
        const SkinningInstanceGPUInfo info = infos[instance.skinningInstanceSlot];
        if (instance.attachBone < info.boneCount)
        {
            colliderTransform = mul(bones[info.transformOffsetMatrices + instance.attachBone], object.model);
            previousColliderTransform = mul(bones[info.previousTransformOffsetMatrices + instance.attachBone], object.prevModel);
        }
    }
    if (HairTransformMoved(object.model, object.prevModel) || HairTransformMoved(colliderTransform, previousColliderTransform))
    {
        return true;
    }
    const uint colliderCount = min(instance.colliderListCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);

    // The root goes nowhere: its rigid pose is where the root is, under this frame's and the previous frame's matrices.
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    const uint restBase = instance.guideRestBase + range.offset;
    const HairGuidePoint root = guidePoints[base];
    const float3 rootRest = guideRest[restBase].xyz;
    if (any(HairFollowRoot(follow, rootRest) != root.position) || any(root.position != HairFollowRoot(previousFollow, rootRest)))
    {
        return true;
    }
    // The rows as the guide was left asleep (each point at rest where its previous position is; from point 2, its velocity's
    // start there too): anything else moved them since, and the solver's frame looks.
    bool rowsAtRest = true;
    bool velocitiesZero = true; // every point's velocity, the kinematic points' too (the grid's own amounts take all of them)
    for (uint pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
    {
        const HairGuidePoint state = guidePoints[base + pointIndex];
        rowsAtRest = rowsAtRest && all(state.previousPosition == state.position) && (pointIndex < 2u || all(state.solverPrevious == state.position));
        velocitiesZero = velocitiesZero && all(state.solverPrevious == state.position);
    }
    if (!rowsAtRest)
    {
        return true;
    }
    // Step S11d (item 4): the colliders that moved, turned or were placed this frame. The guide's box as its broad phase takes it in
    // the solver's frame (its points where they are and their rigid ends), grown as that grows it but at the sleep threshold's
    // speed (above anything a guide that stays asleep has: HairBroadGrow rises with the speed), against each one's swept box: one
    // that comes within it may keep or wake the guide, and the solver's frame decides; one that does not cannot reach it.
    if ((gs_HairColliderFlags & HAIR_GROUP_COLLIDER_DISTURBING) != 0u)
    {
        float3 low = float3(1.0e30f, 1.0e30f, 1.0e30f);
        float3 high = -low;
        for (uint p = 0u; p < pointCount; ++p)
        {
            const float3 position = guidePoints[base + p].position;
            const float3 rigid = HairFollowRoot(follow, guideRest[restBase + p].xyz);
            low = min(low, min(position, rigid));
            high = max(high, max(position, rigid));
        }
        const float seconds = sim.stepSeconds * (float)sim.stepCount;
        const float relax = physicalDrag ? 1.0f : saturate(instance.drag * seconds);
        const float grow = HairBroadGrow(sim, HairMakeAirSource(sim, HAIR_WIND_FRAME, instanceIndex), root.position, seconds, relax, 0.0f,
            sim.sleepSpeed, sim.collisionMargin);
        for (uint c = 0u; c < colliderCount; ++c)
        {
            const uint flags = HairGroupColliderFlags(c);
            if ((flags & HAIR_COLLIDER_STATE_READY) != 0u && (flags & HAIR_GROUP_COLLIDER_DISTURBING) != 0u &&
                HairBroadOverlap(low, high, grow, gs_HairColliderLow[c].xyz, gs_HairColliderHigh[c].xyz))
            {
                return true;
            }
        }
    }

    // The grid's change (the solver's frame puts it into solverPrevious and, the guide asleep, takes it out again: only its size
    // counts here, for the sleep), by HairGridGather's arithmetic; for a guide whose every point is still, by HairGridGatherStill's.
    float gridPicSum = 0.0f;
    float gridPressureSum = 0.0f;
    float fastest = 0.0f; // from point 2: the rows' own speed is zero (above)
    uint gridPoints = 0u;
    if ((sim.gridPicShare > 0.0f || sim.gridPressureStep > 0.0f) && instance.gridResolution != 0u && sim.stepCount != 0u)
    {
        StructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
        const HairGridStateGPU gridState = gridStates[instanceIndex];
        if (gridState.frame == sim.frameNumber && gridState.cellBase == instance.gridCellBase && gridState.resolution == instance.gridResolution)
        {
            StructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
            const float3 reference = HairGridReferenceVelocity(object.model, object.prevModel, sim.gridFrameSeconds);
            if (velocitiesZero && all(reference == 0.0f) && !(sim.gridPressureStep > 0.0f))
            {
                HairGridGatherStill(guidePoints, grid, instance, gridState, sim, reference, base, pointCount, gridPicSum, fastest);
            }
            else
            {
                HairGridGather(guidePoints, guideRest, grid, instance, gridState, sim, reference, base, restBase, pointCount, false, gridPicSum,
                    gridPressureSum, fastest);
            }
            gridPoints = pointCount - 2u;
        }
    }
    uint quietSteps = (storedState & HAIR_GUIDE_STATE_QUIET_MASK) >> HAIR_GUIDE_STATE_QUIET_SHIFT;
    if (sim.stepCount != 0u)
    {
        quietSteps = min(quietSteps + sim.stepCount, 255u);
    }
    if (!(fastest < HAIR_REST_MARGIN * sim.sleepSpeed) || !(gridPicSum < HAIR_REST_MARGIN * sim.sleepSpeed) || quietSteps < sleepSteps)
    {
        return true;
    }

    // Step S17h: a rig's guides only all together (the lanes still here are those that would stay asleep).
    if (rig && WaveActiveCountBits(true) != waveGuides)
    {
        return true;
    }

    // It stays asleep. Its rows: the rigid poses under this frame's root frames, the stamp, the quiet steps; its frames carried.
    RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
    const uint metricBase = instanceIndex * HAIR_SIM_METRIC_COUNT;
    if (rig && HAIR_LANE_LEAD)
    {
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_TIE_SLIDE], asuint(abs(guidePoints[base].scratch0))); // as the frame's end keeps it
    }
    for (uint p = 0u; p < pointCount; ++p)
    {
        const float3 rest = guideRest[restBase + p].xyz;
        guidePoints[base + p].rigid = HairFollowRoot(follow, rest);
        guidePoints[base + p].previousRigid = HairFollowRoot(previousFollow, rest);
    }
    if (HAIR_LANE_LEAD && guidePoints[base + 1u].guideState != HAIR_GUIDE_STAMP(instanceIndex, sim.frameNumber - 1u))
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STALE_GUIDES], 1u);
    }
    guidePoints[base + 1u].guideState = HAIR_GUIDE_STAMP(instanceIndex, sim.frameNumber);
    guidePoints[base].guideState = (storedState & ~(HAIR_GUIDE_STATE_CHANGED | HAIR_GUIDE_STATE_QUIET_MASK)) |
        (quietSteps << HAIR_GUIDE_STATE_QUIET_SHIFT) | HAIR_GUIDE_STATE_ASLEEP;
    RWStructuredBuffer<float4> guideFrames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES];
    for (uint s = 0u; s + 1u < pointCount && (!fast || (instance.simFlags & HAIR_SIM_FLAG_ROD) != 0u); ++s)
    {
        guideFrames[2u * (base + s) + 1u] = guideFrames[2u * (base + s)];
    }

    // The frame's metrics, as the end of the solver's frame measures a guide that took no substep.
    const uint solidMask = HairSolidColliderMask(instance);
    float stretchMax = 0.0f;
    float stretchSum = 0.0f;
    float speedMax = 0.0f;
    float speedSum = 0.0f;
    float deviationSum = 0.0f;
    float clearance = 1.0e6f;
    float motion = 0.0f;
    float compressionMax = 0.0f;
    uint strainBins[HAIR_SIM_METRIC_STRAIN_BINS / 4u];
    uint binIndex;
    for (binIndex = 0u; binIndex < HAIR_SIM_METRIC_STRAIN_BINS / 4u; ++binIndex)
    {
        strainBins[binIndex] = 0u;
    }
    const HairGuidePoint rootPoint = guidePoints[base];
    const float3 rootMotion = rootPoint.position - rootPoint.previousPosition;
    HairGuidePoint lowerPoint = guidePoints[base + 1u];
    for (uint m = 2u; m < pointCount; ++m)
    {
        const HairGuidePoint state = guidePoints[base + m];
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
        for (uint pending = solidMask; pending != 0u; pending &= pending - 1u)
        {
            const HairColliderMotion collider = HairColliderOf(firstbitlow(pending));
            float3 normal;
            float3 nearest;
            float parameter;
            clearance = min(clearance, collider.kind == HAIR_COLLIDER_KIND_FIELD
                ? HairColliderGap(collider, state.position, 1.0f, 0.0f, normal, nearest, parameter)
                : HairCapsuleDistance(state.position, collider.a1, collider.b1, collider.radius, nearest, parameter));
        }
        lowerPoint = state;
    }
    if (!HAIR_LANE_LEAD)
    {
        return false; // (step S17h: the guide's first lane counts it)
    }
    const float simulatedPoints = (float)pointCount - 2.0f;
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
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_SUM],
        (uint)min(stretchSum / simulatedPoints / HAIR_SIM_METRIC_STRETCH_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SPEED_MAX], asuint(speedMax));
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SPEED_SUM],
        (uint)min(speedSum / simulatedPoints / HAIR_SIM_METRIC_SPEED_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_DEVIATION_SUM],
        (uint)min(deviationSum / simulatedPoints / HAIR_SIM_METRIC_DEVIATION_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    if (gridPoints != 0u)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GRID_POINTS], gridPoints);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GRID_PIC_SUM], (uint)min(gridPicSum / HAIR_SIM_METRIC_SPEED_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GRID_PRESSURE_SUM],
            (uint)min(gridPressureSum / HAIR_SIM_METRIC_SPEED_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    }
    if (solidMask != 0u)
    {
        const int units = (int)clamp(clearance / HAIR_SIM_METRIC_DISTANCE_UNIT, -2.0e9f, 2.0e9f);
        InterlockedMin(metrics[metricBase + HAIR_SIM_METRIC_COLLIDER_DISTANCE], (uint)units + HAIR_SIM_METRIC_DISTANCE_BIAS);
    }
    if (stretchMax > HAIR_SIM_METRIC_STRETCH_LIMIT)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCHED_GUIDES], 1u);
    }
    if ((sim.testFlags & HAIR_SIM_TEST_BROAD_CHECK) != 0u)
    {
        const int units = (int)clamp(1.0e6f / HAIR_SIM_METRIC_DISTANCE_UNIT, -2.0e9f, 2.0e9f);
        InterlockedMin(metrics[metricBase + HAIR_SIM_METRIC_BROAD_CLOSEST], (uint)units + HAIR_SIM_METRIC_DISTANCE_BIAS);
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_LEVEL_GUIDES + min(binding.level, HAIR_MAX_GUIDE_LEVELS - 1u)], 1u);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SIMULATED_POINTS], pointCount);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SLEEPING_GUIDES], 1u);
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_STEADY_MOTION], asuint(motion));
    return false;
}

#endif // HAIR_SIMULATE_SHARED_HLSLI
