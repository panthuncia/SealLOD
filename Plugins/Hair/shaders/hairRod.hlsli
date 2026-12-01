#ifndef HAIR_ROD_HLSLI
#define HAIR_ROD_HLSLI

// The rod solver (HairSimFrameGPU::solver HAIR_SOLVER_ROD), called by hairSimulate.hlsl: a guide is a Kirchhoff rod (an
// inextensible, unshearable Cosserat rod) with a material frame per segment (Hair.GuideFrames), bend and twist measured
// between neighbouring frames, and a sag-free rest state (HairGuideRodRest). HairRodShared.h holds the rows, the frames
// and the block arithmetic, the same text HairCoreTests runs on the CPU (tests/HairRodCpu.h); docs/hair.md, "The rod
// solver", has the model.
//
// A substep, after the integration and the shape pull: the colliders are projected and the points they hold are in
// contact (and, with hair.sim rod_stick, held by static friction where the collider has carried them: HairRodHeld); the
// frames are carried onto their segments as they now are (HairRodCarryFrames); one banded solve takes bend,
// stretch and twist of the whole strand at once (four rows a point: two bend rows, the stretch row of its segment and the
// twist row of its joint, block pentadiagonal with 4x4 blocks, factored by block Cholesky from the root and solved from
// the tip), with a point in contact unable to move into its colliders, and taken again without the contacts it would
// pull on (unilateral contact); then collide (the first time with Coulomb friction, HairRodFrictionMove) and the exact
// stretch solve, three times, and collide; then the frames' update to torque equilibrium (HairRodUpdateFrames, iterated).
//
// Between the sweeps a point's factors live in its own guide row (the lower triangle of L_ii in scratch0, scratch1,
// solverSeconds, guideState, previousRigid and rigid: fields the solver rewrites before anyone reads them) and in five
// float4 of Hair.SimScratch (L(i, i-1)'s four rows and the forward solution; the back sweep leaves the move it gave the
// point and its normal reaction in the last). The back sweep puts rigid, previousRigid and solverSeconds back. A point's
// guideBlend holds, through a substep, the normal reaction its contacts gave it (metres: every correction along a
// collider's normal) up to the friction, which it bounds.
//
// Hair.GuideFrames holds two float4 a guide row: the frame of the segment that starts at the row's point (a quaternion
// from the groom's rest space to the world), this frame's and the previous frame's (for the evaluate pass's previous
// positions). The last point's row holds none.

#include "Hair/HairRodShared.h"

#define HAIR_ROD_SCRATCH_STRIDE 13u
// Step S9: Hair.SimScratch is lent per frame (HairInstanceGPU::simScratchBase): a guide row's scratch is at its row less the
// instance's first guide row plus the instance's first scratch row. The simulate pass sets the shift once per thread.
static uint g_HairScratchShift = 0u;
uint HairRodScratchSlot(uint row)
{
    return HAIR_ROD_SCRATCH_STRIDE * (row + g_HairScratchShift);
}
// The eighth (stage 4 M1, with the physical drag; the rod and cosserat solvers): the air the point sees this frame, the local
// mean velocity of the hair about it (xyz, m/s) and, packed as two halves in w, its transmittance (low) and its inverse mass in
// the solve this substep (high; HairDragSolveWeight). The simulate pass writes the first at the frame's start and the second
// in each substep's integration.
#define HAIR_ROD_SCRATCH_AIR 7u
// The ninth (stage 4 M3, a guide point that reads the local air field with the porous coupling): x the fibre volume fraction
// about it (times the field's weight), whose array drag its substeps take (HairDragArrayAcross / Along), and yzw the direction
// of the free air relative to the hair about it at the frame's start (the momentum balance's measure).
#define HAIR_ROD_SCRATCH_POROUS 8u
// The tenth to twelfth (step S10a, hair.sim rod_guarded): the guide's state as a guarded part starts, which a part taken back
// restores (HairRodGuardSave / HairRodGuardRestore): position and solverSeconds, solverPrevious and guideBlend, and the frame
// of the segment that starts at the point.
#define HAIR_ROD_SCRATCH_GUARD 9u
// The thirteenth (step S10e, hair.sim rod_field_faces): the second face of a mesh field's valley admitted for the point this
// substep (HAIR_ROD_FACE_ADMITTED in its admission code): the face's normal (xyz) and the point's gap to the face's plane at
// the solve's start (w).
#define HAIR_ROD_SCRATCH_FACE 12u
// Step S10e (hair.sim rod_field_faces, HAIR_SIM_TEST_FIELD_FACES): set once per thread by the simulate pass.
static bool g_HairFieldFaces = false;
// Whether the drag is in the rod solve's mass this dispatch (HAIR_SIM_AIR_DRAG_IN_SOLVE with the physical drag): set once per
// thread by the simulate pass. Without it every point's inverse mass is 1, exactly as before stage 4 M1.
static bool g_HairDragInSolve = false;

float HairRodAirTransmittance(float4 air)
{
    return f16tof32(asuint(air.w) & 0xFFFFu);
}

float4 HairRodPackAir(float3 velocity, float transmittance, float weight)
{
    return float4(velocity, asfloat(f32tof16(transmittance) | (f32tof16(weight) << 16u)));
}

// A point's inverse mass in the solve and the stretch passes this substep: 1 without the drag in the mass.
float HairRodSolveWeight(RWStructuredBuffer<float4> scratch, uint row)
{
    return g_HairDragInSolve ? f16tof32(asuint(scratch[HairRodScratchSlot(row) + HAIR_ROD_SCRATCH_AIR].w) >> 16u) : 1.0f;
}
// The sixth float4 of a point's scratch: the move static friction made to hold it on its collider at the substep's start
// (w 1), which a point that then slides gives back (HairRodUndoSolve; with friction through the solve it keeps the move,
// w 2: where it was held is then its position at the solve's start plus it).
#define HAIR_ROD_SCRATCH_HELD 5u
// The seventh (step S4e, hair.sim rod_friction_solve): a held point's holding impulse (xyz, per unit mass in metres) and
// normal impulse (w) from the last solve, or, once it slides, its kinetic friction impulse, prescribed in the next solves.
#define HAIR_ROD_SCRATCH_FRICTION 6u
// Friction through the solve: a stretch row between two points the solve cannot move (held, or point 1) is left out with
// this compliance (over h^2); its residual is a demand on the held ends instead.
#define HAIR_ROD_ANCHOR_COMPLIANCE 1.0e20f
// A point within this distance of a collider's margin is in contact: the solve does not let it into the surface.
#define HAIR_ROD_CONTACT_BAND 1.0e-5f
// The most solves a substep takes: each after the first lets go of the contacts the one before would have pulled on. The
// last keeps the contacts it has.
#define HAIR_ROD_CONTACT_SOLVES 3u
// The frames' update is a Newton step of the twist energy over the frames' turns; it is repeated until no frame turns by
// more than HAIR_ROD_TWIST_TOLERANCE radians, at most HAIR_ROD_TWIST_ITERATIONS times (docs/hair.md, "The rod
// solver", has the measurements these come from).
#define HAIR_ROD_TWIST_ITERATIONS 4u
#define HAIR_ROD_TWIST_TOLERANCE 1.0e-4f

struct HairRodParameters
{
    float bendCompliance; // at segments of HAIR_ROD_REFERENCE_LENGTH
    float twistRatio;     // GJ / EI
    float inverseStepSquared;
    float substepSeconds;
    float forceScale;     // gravity's magnitude over the build gravity
    float scale;          // the entity's: groom lengths to world lengths
    float margin;         // collision margin
    float staticFriction; // mu_s: how much tangential holding a held point's normal reaction allows
    float kineticFriction; // mu_k
    float frictionSolve;   // 1: friction through the solve (hair.sim rod_friction_solve, step S4e; with rod_stick)
    float materialLength;  // the fibre each segment stands for: the guide's mean rest chord, world metres (HairRodBendComplianceOf, step S4f)
};

// Which contact normals of each point the solve has let go of this substep: bit i - 2 of a uint2 is point i's (a guide
// has at most 65 points). `a` for a point's first contact normal, `b` for its second (HairRodContactNormals' order).
// `held`: the points static friction holds where they lay at the substep's start (the solve does not move them), and
// `slid`: those of them it could not hold, which slide from the next solve on.
struct HairRodReleased
{
    uint2 a;
    uint2 b;
    uint2 held;
    uint2 slid;
};


bool HairRodBit(uint2 mask, uint i)
{
    const uint bit = i - 2u;
    return (((bit < 32u ? mask.x : mask.y) >> (bit & 31u)) & 1u) != 0u;
}

// Step S10a, the guarded substep (HAIR_ROD_GUARD_* in HairRodShared.h): what a part may take back.
void HairRodGuardSave(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> guideFrames, RWStructuredBuffer<float4> scratch,
    uint base, uint pointCount)
{
    for (uint i = 0u; i < pointCount; ++i)
    {
        const HairGuidePoint state = guidePoints[base + i];
        const uint slot = HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD;
        scratch[slot] = float4(state.position, state.solverSeconds);
        scratch[slot + 1u] = float4(state.solverPrevious, state.guideBlend);
        scratch[slot + 2u] = i + 1u < pointCount ? guideFrames[2u * (base + i)] : float4(0.0f, 0.0f, 0.0f, 1.0f);
    }
}

void HairRodGuardRestore(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> guideFrames, RWStructuredBuffer<float4> scratch,
    uint base, uint pointCount)
{
    for (uint i = 0u; i < pointCount; ++i)
    {
        const uint slot = HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD;
        HairGuidePoint state = guidePoints[base + i];
        const float4 a = scratch[slot];
        const float4 b = scratch[slot + 1u];
        state.position = a.xyz;
        state.solverSeconds = a.w;
        state.solverPrevious = b.xyz;
        state.guideBlend = b.w;
        guidePoints[base + i] = state;
        if (i + 1u < pointCount)
        {
            guideFrames[2u * (base + i)] = scratch[slot + 2u];
        }
    }
}

// The guard's forecast: whether any point from 2 on moved, since the part's start (its kept position), further from its
// parent's move than HAIR_ROD_GUARD_FORECAST of their rest edge (point 2's parent is the kinematic point 1).
bool HairRodGuardForecastSplits(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, uint base, uint pointCount)
{
    float3 parentMove = guidePoints[base + 1u].position - scratch[HairRodScratchSlot(base + 1u) + HAIR_ROD_SCRATCH_GUARD].xyz;
    float3 parentRigid = guidePoints[base + 1u].rigid;
    for (uint i = 2u; i < pointCount; ++i)
    {
        const HairGuidePoint state = guidePoints[base + i];
        const float3 move = state.position - scratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD].xyz;
        if (HairRodGuardSplits(move, parentMove, length(state.rigid - parentRigid)))
        {
            return true;
        }
        parentMove = move;
        parentRigid = state.rigid;
    }
    return false;
}

// The largest |strain| of a guide's segments from point 1 on, a segment between two kinematic points (point 1 or pins) left
// out: the substep-end measure (HAIR_SIM_METRIC_SUBSTEP_STRAIN_MAX) and the guard's.
float HairRodGuardStrain(RWStructuredBuffer<HairGuidePoint> guidePoints, uint base, uint pointCount, uint2 pins)
{
    float worst = 0.0f;
    float3 lowerPosition = guidePoints[base + 1u].position;
    float3 lowerRigid = guidePoints[base + 1u].rigid;
    for (uint i = 2u; i < pointCount; ++i)
    {
        const float3 upperPosition = guidePoints[base + i].position;
        const float3 upperRigid = guidePoints[base + i].rigid;
        if (!((i == 2u || HairRodBit(pins, i - 1u)) && HairRodBit(pins, i)))
        {
            worst = max(worst, HairRodSegmentStrain(lowerPosition, upperPosition, length(upperRigid - lowerRigid)));
        }
        lowerPosition = upperPosition;
        lowerRigid = upperRigid;
    }
    return worst;
}

uint2 HairRodSetBit(uint2 mask, uint i)
{
    const uint bit = i - 2u;
    return bit < 32u ? uint2(mask.x | (1u << bit), mask.y) : uint2(mask.x, mask.y | (1u << (bit & 31u)));
}

// A point held by static friction in this solve: held at the start, not slid since, its first normal not let go of.
bool HairRodHeld(HairRodReleased released, uint i)
{
    return HairRodBit(released.held, i) && !HairRodBit(released.slid, i) && !HairRodBit(released.a, i);
}

HairQuat HairRodLoadFrame(RWStructuredBuffer<float4> frames, uint row, uint slot)
{
    const float4 f = frames[2u * row + slot];
    return HairQuatMake(f.xyz, f.w);
}

void HairRodStoreFrame(RWStructuredBuffer<float4> frames, uint row, uint slot, HairQuat q)
{
    frames[2u * row + slot] = float4(q.v, q.w);
}

// The root's orientation: groom rest space -> world (HairFollowRoot without position or scale).
HairQuat HairRodRootRotation(HairRootFollow follow)
{
    return HairQuatFromColumns(mul(mul(follow.restBasis, float3(1.0f, 0.0f, 0.0f)), follow.basis),
        mul(mul(follow.restBasis, float3(0.0f, 1.0f, 0.0f)), follow.basis), mul(mul(follow.restBasis, float3(0.0f, 0.0f, 1.0f)), follow.basis));
}

// The normals of the first two colliders whose surface (plus the margin) a point is on (zero for none), colliders at this
// substep's pose: the surface as it is when the solve runs.
void HairRodContactNormals(float3 x, uint colliderMask, float frameShare, float margin, out float3 a, out float3 b)
{
    a = float3(0.0f, 0.0f, 0.0f);
    b = a;
    uint found = 0u;
    for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u) // step S11b: the guide's colliders
    {
        if (HairColliderFar(firstbitlow(pending), x, margin + HAIR_ROD_CONTACT_BAND))
        {
            continue; // step S12b: not in contact
        }
        float3 n;
        float3 surface;
        float parameter;
        const float gap = HairSlotGap(firstbitlow(pending), x, frameShare, margin, n, surface, parameter);
        if (gap <= HAIR_ROD_CONTACT_BAND && found < 2u)
        {
            if (found == 0u)
            {
                a = n;
            }
            else
            {
                b = n;
            }
            ++found;
        }
    }
}

// Contact admission (step S4c, hair.sim rod_admit): the colliders a solve took a point into, kept for the substep in the
// w of its HAIR_ROD_SCRATCH_HELD row (which only a held point uses otherwise): -(1 + a + 256 b), a and b the colliders' slots in
// the instance's list (step S11d: 8 bits each, was 4), HAIR_ROD_NOT_ADMITTED for none.
#define HAIR_ROD_NOT_ADMITTED 255u
// Step S10e: an admission code's slot holding this is a mesh field's second face (HAIR_ROD_SCRATCH_FACE), not a collider.
#define HAIR_ROD_FACE_ADMITTED 254u
#define HAIR_ROD_ADMITTED_NONE (HAIR_ROD_NOT_ADMITTED | (HAIR_ROD_NOT_ADMITTED << 8u))
// A field face the solve takes a point into is a second face when its normal is more than this cosine's angle (10 degrees)
// from the face the point lies on. Step S10f: 30 degrees (S10e) left a 29 degree valley on the bust (the closed field's
// crease by the ear) admitted in some substeps only, as the sampled normals straddled the threshold: a point the pull
// pressed into it took the other face's projection every seventh substep, a period-7 cycle at 85 mm/s (combed shake_hard).
// Only a point the solve takes inside the field is tested, which a smooth convex surface never does and a smooth concave
// one (the closing's fillets) does only by less than the contact band for a substep's moves.
#define HAIR_ROD_FACE_COSINE 0.985f

uint HairRodAdmittedCode(float4 held)
{
    return held.w < -0.5f ? (uint)(-held.w + 0.5f) - 1u : HAIR_ROD_ADMITTED_NONE;
}

// A point's contact in the solve: the span of the normals it has not been let go of, those of the colliders it lies on
// (gap 0) then those of the colliders admitted for it (with their gaps, at the point as it is); and the move the admitted
// ones prescribe (HairRodAdmittedMove; zero without).
HairRodContact HairRodPointContact(float3 x, uint colliderMask, float frameShare,
    float margin, HairRodReleased released, uint i, float4 held, float4 friction, float4 face, bool frictionSolve, out float3 a, out float3 b,
    out float3 prescribed)
{
    HairRodContactNormals(x, colliderMask, frameShare, margin, a, b);
    prescribed = float3(0.0f, 0.0f, 0.0f);
    const uint code = HairRodAdmittedCode(held);
    if (code != HAIR_ROD_ADMITTED_NONE)
    {
        float gapA = 0.0f;
        float gapB = 0.0f;
        for (uint slot = 0u; slot < 2u; ++slot)
        {
            const uint c = (code >> (8u * slot)) & 255u;
            if (c != HAIR_ROD_FACE_ADMITTED && (c >= 32u || ((colliderMask >> c) & 1u) == 0u))
            {
                continue;
            }
            float3 n = face.xyz; // step S10e: a field's second face is the plane kept for it (its gap at x, the solve's start)
            float gap = face.w;
            if (c != HAIR_ROD_FACE_ADMITTED)
            {
                float3 surface;
                float parameter;
                gap = HairSlotGap(c, x, frameShare, margin, n, surface, parameter);
            }
            if (dot(a, a) < 0.5f)
            {
                a = n;
                gapA = gap;
            }
            else if (dot(b, b) < 0.5f)
            {
                b = n;
                gapB = gap;
            }
        }
        prescribed = HairRodAdmittedMove(a, gapA, b, gapB, !HairRodBit(released.a, i), !HairRodBit(released.b, i));
    }
    // Friction through the solve (step S4e): a point that slid carries its kinetic friction impulse into the solve.
    if (frictionSolve && HairRodBit(released.held, i) && HairRodBit(released.slid, i) && !HairRodBit(released.a, i) && held.w > 1.5f)
    {
        prescribed += friction.xyz;
    }
    HairRodContact contact = HairRodContactSpan(a, b, !HairRodBit(released.a, i), !HairRodBit(released.b, i));
    contact.keep = HairRodHeld(released, i) && dot(contact.e0, contact.e0) > 0.5f ? 0.0f : 1.0f;
    return contact;
}

// The stiffness factor of a point's rows (local stiffening, step S4a): HairGuideRodRest::stiffness, 0 meaning 1.
float HairRodStiffness(HairGuideRodRest rest)
{
    return rest.stiffness > 0.0f ? rest.stiffness : 1.0f;
}

// Point i's rows (i >= 2), and its bend compliance. `rest*` are the groom-space rest points i, i-1, i-2.
HairRodRows HairRodPointRows(RWStructuredBuffer<float4> frames, HairGuideRodRest rest, HairRodParameters p, uint base, uint i, float3 x,
    float3 parent, float3 grand, float3 restPoint, float3 restParent, float3 restGrand, float3 fallback, out float bendCompliance)
{
    const float3 restOffset = (restPoint - restParent) * p.scale;
    const float restLength = length(restOffset);
    bendCompliance = HairRodBendComplianceOf(p.bendCompliance, restLength, p.materialLength) / HairRodStiffness(rest);
    const float twistCompliance = HairRodTwistCompliance(bendCompliance, p.twistRatio, restLength);
    return HairMakeRodRows(x, parent, grand, HairRodLoadFrame(frames, base + i - 2u, 0u), HairSfNormalize(restParent - restGrand, fallback),
        HairRodLoadFrame(frames, base + i - 1u, 0u), HairSfNormalize(restPoint - restParent, fallback), restOffset,
        HairRodRestShift(rest.bend, bendCompliance, p.forceScale, restLength), HAIR_ROD_STRETCH_COMPLIANCE * rest.tension * p.forceScale,
        HairRodRestTwist(rest.twist * p.scale, twistCompliance, p.forceScale), fallback);
}

HairBlock4 HairRodCompliance(float bendCompliance, HairRodParameters p)
{
    return HairBlock4Diagonal(float4(bendCompliance, bendCompliance, HAIR_ROD_STRETCH_COMPLIANCE, bendCompliance / p.twistRatio) *
        p.inverseStepSquared);
}

// One solve. `traceRow`: the substep's first row in Hair.SimTrace when this guide is traced (HAIR_SIM_TRACE_* in
// HairRuntimeGPUTypes.h), HAIR_INVALID_INDEX otherwise; the solve writes each point's contact rows and multipliers there.
// Unless `lastSolve`, a contact normal the solve would pull on is let go of (`released`), and the count of those is returned:
// the moves are then taken back (HairRodUndoSolve) and the caller solves again.
uint HairRodSolve(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, RWStructuredBuffer<float4> frames,
    StructuredBuffer<HairGuideRodRest> rests, StructuredBuffer<float4> restPoints, uint restBase, uint base,
    uint restRow, uint pointCount, HairRootFollow follow, HairRootFollow previousFollow, HairRodParameters p,
    uint colliderMask, float frameShare, RWStructuredBuffer<uint> trace, uint traceRow,
    inout HairRodReleased released, bool lastSolve, inout uint admissions, inout uint overshoots, uint2 pins, uint clampFirst, uint clampLast,
    out float3 clampReaction)
{
    // Step S7: pinned points (bit i - 2 of `pins`) are held where they are (W = 0, no contact of their own); rows over pinned
    // points only are left out (an anchor's compliance). `clampReaction`: the rows' push on points clampFirst .. clampLast (a
    // tie's clamp: its pinned run, with the kinematic points when the run reaches them), what holds the hair there, per unit
    // mass over the substep.
    clampReaction = float3(0.0f, 0.0f, 0.0f);
    const float3 fallback = follow.basis[2];
    const float3 zero3 = float3(0.0f, 0.0f, 0.0f);
    const float4 zero4 = float4(0.0f, 0.0f, 0.0f, 0.0f);

    // From the root: rows, blocks, factors.
    HairGrad4 previousPoint = (HairGrad4)0;  // point i-1's rows at itself
    HairGrad4 previousParent = (HairGrad4)0; // ... at its parent (i-2)
    HairGrad4 previous2Point = (HairGrad4)0; // point i-2's rows at itself
    HairBlock4 lDiag1 = HairBlock4Diagonal(float4(1.0f, 1.0f, 1.0f, 1.0f));
    HairBlock4 lDiag2 = lDiag1;
    HairBlock4 lBefore1 = HairBlock4Zero();
    float4 y1 = zero4;
    float4 y2 = zero4;
    float3 x2 = guidePoints[base].position;
    float3 x1 = guidePoints[base + 1u].position;
    float3 restGrand = restPoints[restBase].xyz;
    float3 restParent = restPoints[restBase + 1u].xyz;
    HairRodContact contact1 = HairRodNoContact(); // the kinematic points are never in contact
    HairRodContact contact2 = contact1;
    float3 prescribed1 = zero3; // points i-1's and i-2's admitted contacts' prescribed moves
    float3 prescribed2 = zero3;
    float3 normalA;
    float3 normalB;
    float3 prescribed;
    uint i;
    for (i = 2u; i < pointCount; ++i)
    {
        HairGuidePoint state = guidePoints[base + i];
        const float3 restPoint = restPoints[restBase + i].xyz;
        const bool pinned = HairRodBit(pins, i);
        HairRodContact contact = HairRodNoContact();
        contact.keep = 0.0f;
        prescribed = zero3;
        // (Step S12c: a pinned point's contacts are not worked out at all: it has none. Under a cover most of a guide's points are
        // pinned inside the shell's field, and each solve's two sweeps queried it for every one of them.)
        if (!pinned)
        {
            contact = HairRodPointContact(state.position, colliderMask, frameShare, p.margin, released, i,
                scratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_HELD], scratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_FRICTION],
                scratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_FACE], p.frictionSolve > 0.5f, normalA, normalB, prescribed);
            contact.keep *= HairRodSolveWeight(scratch, base + i); // stage 4 M1: the drag in the mass (1 without)
        }
        float bendCompliance;
        const HairRodRows rows = HairRodPointRows(frames, rests[restRow + i], p, base, i, state.position, x1, x2, restPoint, restParent, restGrand,
            fallback, bendCompliance);
        HairBlock4 rowCompliance = HairRodCompliance(bendCompliance, p);
        if (pinned && (i < 3u || HairRodBit(pins, i - 1u)))
        {
            rowCompliance.r2.z = HAIR_ROD_ANCHOR_COMPLIANCE;
            if (i < 4u || HairRodBit(pins, i - 2u))
            {
                rowCompliance = HairBlock4Diagonal(float4(HAIR_ROD_ANCHOR_COMPLIANCE, HAIR_ROD_ANCHOR_COMPLIANCE, HAIR_ROD_ANCHOR_COMPLIANCE,
                    HAIR_ROD_ANCHOR_COMPLIANCE));
            }
        }
        if (p.frictionSolve > 0.5f && contact.keep == 0.0f && (i == 2u || HairRodHeld(released, i - 1u)))
        {
            rowCompliance.r2.z = HAIR_ROD_ANCHOR_COMPLIANCE; // a stretch row between anchors (step S4e)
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
        HairBlock4 lNear;
        HairBlock4 lDiag;
        float4 y;
        // The admitted contacts' prescribed moves (zero without): -J p on the right side.
        float4 rhs = zero4 - rows.value - HairGrad4Normal(rows.own, prescribed);
        if (i >= 3u)
        {
            rhs -= HairGrad4Normal(rows.parent, prescribed1);
        }
        if (i >= 4u)
        {
            rhs -= HairGrad4Normal(rows.grand, prescribed2);
        }
        HairFactorRow4(diagonal, nearBlock, farBlock, rhs, lDiag1, lBefore1, y1, lDiag2, y2, lNear, lDiag, y);

        x2 = x1;
        x1 = state.position;
        restGrand = restParent;
        restParent = restPoint;
        contact2 = contact1;
        contact1 = contact;
        prescribed2 = prescribed1;
        prescribed1 = prescribed;
        state.scratch0 = lDiag.r0.x;
        state.scratch1 = lDiag.r1.x;
        state.solverSeconds = lDiag.r1.y;
        state.guideState = asuint(lDiag.r2.x);
        state.previousRigid = float3(lDiag.r2.y, lDiag.r2.z, lDiag.r3.x);
        state.rigid = float3(lDiag.r3.y, lDiag.r3.z, lDiag.r3.w);
        guidePoints[base + i] = state;
        const uint slot = HairRodScratchSlot(base + i);
        scratch[slot] = lNear.r0;
        scratch[slot + 1u] = lNear.r1;
        scratch[slot + 2u] = lNear.r2;
        scratch[slot + 3u] = lNear.r3;
        scratch[slot + 4u] = y;

        previous2Point = previousPoint;
        previousPoint = rows.own;
        previousParent = rows.parent;
        lDiag2 = lDiag1;
        lDiag1 = lDiag;
        lBefore1 = lNear;
        y2 = y1;
        y1 = y;
    }

    // From the tip: the multipliers, the moves, and the rows' rigid poses back.
    float3 movedPoint = zero3;  // point i's move so far
    float3 movedParent = zero3; // i-1's
    float3 movedGrand = zero3;  // i-2's
    float4 lambda1 = zero4;
    float4 lambda2 = zero4;
    HairGrad4 nextGrand = (HairGrad4)0;  // point i+1's rows at its grandparent (i-1)
    HairGrad4 next2Grand = (HairGrad4)0; // point i+2's rows at i
    HairBlock4 nearAfter = HairBlock4Zero(); // L(i+1, i)
    const uint last = pointCount - 1u;
    float3 restPoint = restPoints[restBase + last].xyz;
    restParent = restPoints[restBase + last - 1u].xyz;
    float3 xParent = guidePoints[base + last - 1u].position;
    uint releases = 0u;
    float3 childDemand = zero3; // friction through the solve: the anchor stretch row of point i+1's demand on point i
    for (i = last; i >= 2u; --i)
    {
        HairGuidePoint state = guidePoints[base + i];
        restGrand = restPoints[restBase + i - 2u].xyz;
        const float3 xGrand = guidePoints[base + i - 2u].position;
        const uint heldSlot = HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_HELD;
        const float4 heldRow = scratch[heldSlot];
        const uint frictionSlot = HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_FRICTION;
        const float4 frictionRow = scratch[frictionSlot];
        const float solveWeight = HairRodSolveWeight(scratch, base + i);
        const bool pinned = HairRodBit(pins, i);
        HairRodContact contact = HairRodNoContact();
        contact.keep = 0.0f;
        prescribed = zero3;
        normalA = zero3;
        normalB = zero3;
        if (!pinned) // (step S12c: as in the forward sweep)
        {
            contact = HairRodPointContact(state.position, colliderMask, frameShare, p.margin, released, i, heldRow, frictionRow,
                scratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_FACE], p.frictionSolve > 0.5f, normalA, normalB, prescribed);
            contact.keep *= solveWeight;
        }
        float bendCompliance;
        const HairRodRows rows = HairRodPointRows(frames, rests[restRow + i], p, base, i, state.position, xParent, xGrand, restPoint, restParent,
            restGrand, fallback, bendCompliance);
        const uint slot = HairRodScratchSlot(base + i);
        HairBlock4 lNear;
        lNear.r0 = scratch[slot];
        lNear.r1 = scratch[slot + 1u];
        lNear.r2 = scratch[slot + 2u];
        lNear.r3 = scratch[slot + 3u];
        const float4 y = scratch[slot + 4u];
        HairBlock4 lDiag;
        lDiag.r0 = float4(state.scratch0, 0.0f, 0.0f, 0.0f);
        lDiag.r1 = float4(state.scratch1, state.solverSeconds, 0.0f, 0.0f);
        lDiag.r2 = float4(asfloat(state.guideState), state.previousRigid.x, state.previousRigid.y, 0.0f);
        lDiag.r3 = float4(state.previousRigid.z, state.rigid.x, state.rigid.y, state.rigid.z);
        const HairBlock4 farAfterT = HairBlock4Transpose(HairGrad4Outer(next2Grand, rows.own, contact)); // zero until i + 2 is a point
        const float4 lambda = HairBackRow4(lDiag, y, nearAfter, lambda1, farAfterT, lambda2);
        movedPoint += HairGrad4Apply(rows.own, lambda);
        if (i >= 3u)
        {
            movedParent += HairGrad4Apply(rows.parent, lambda);
        }
        if (i >= 4u)
        {
            movedGrand += HairGrad4Apply(rows.grand, lambda);
        }
        // Step S7: the clamp's reaction (the kinematic points' share too: the clamp's couple reaches them).
        clampReaction += (i >= clampFirst && i <= clampLast ? HairGrad4Apply(rows.own, lambda) : zero3) +
            (i - 1u >= clampFirst && i - 1u <= clampLast ? HairGrad4Apply(rows.parent, lambda) : zero3) +
            (i - 2u >= clampFirst && i - 2u <= clampLast ? HairGrad4Apply(rows.grand, lambda) : zero3);

        // A point is written when the loop reaches it: the rows of i+1 and i+2 that also move it came first. A point
        // in contact does not move into its colliders, and a normal the move would pull it away from is let go of.
        // `wanted`: the move the rows give it against what its admitted contacts prescribe.
        const float3 wanted = movedPoint - prescribed;
        // Friction through the solve (step S4e): the anchor stretch rows' residuals as demands on their held ends (each the
        // share it would take if free), then the impulse that holds a held point (the slide its holding took back and the
        // rows' push along the surface) against the cone of its normal impulse.
        float3 demand = childDemand;
        childDemand = zero3;
        bool overCone = false;
        float3 kinetic = zero3;
        if (p.frictionSolve > 0.5f && contact.keep == 0.0f && !pinned)
        {
            if (i == 2u || HairRodHeld(released, i - 1u))
            {
                const float share = i == 2u ? 1.0f : 0.5f;
                demand += rows.own.r2 * (rows.value.z * share);
                childDemand = rows.own.r2 * (0.0f - rows.value.z * share);
            }
            float3 required = heldRow.xyz - movedPoint + demand;
            required -= contact.e0 * dot(required, contact.e0) + contact.e1 * dot(required, contact.e1);
            const float normal = max(state.guideBlend + HairContactReaction(wanted, contact), 0.0f);
            const float size = length(required);
            overCone = size > p.staticFriction * normal;
            kinetic = size > 0.0f ? required * min(1.0f, p.kineticFriction * normal / size) : required;
            scratch[frictionSlot] = float4(overCone && !lastSolve ? kinetic : required, normal);
        }
        if (!lastSolve && !pinned && !HairRodBit(released.a, i) && !HairRodBit(released.b, i) && !HairRodBit(released.held, i))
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
                // Step S12b: a collider far from where the point is and where the solve takes it does not take it in.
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
                    continue; // lies on it already, or the solve does not take it in
                }
                code = (code & 255u) == HAIR_ROD_NOT_ADMITTED ? (code & 0xFF00u) | c : (code & 255u) | (c << 8u);
                ++count;
            }
            // Step S10e (hair.sim rod_field_faces): a point on one face of a mesh field's valley that this solve takes into the
            // field under another face (normals more than 10 degrees apart, HAIR_ROD_FACE_COSINE) has that face admitted as a second contact: the
            // field is one collider, so the loop above never admits it, and the point would otherwise go from face to face
            // in alternate substeps (the ear-front cycle). The face is the plane through where the solve took the point.
            for (uint pending = colliderMask; pending != 0u && g_HairFieldFaces && count < 2u && had == 1u && code == HAIR_ROD_ADMITTED_NONE;
                 pending &= pending - 1u)
            {
                const uint f = firstbitlow(pending);
                if (gs_HairColliders[f].kind != HAIR_COLLIDER_KIND_FIELD || HairColliderFar(f, state.position, p.margin + HAIR_ROD_CONTACT_BAND))
                {
                    continue; // (step S12b: a field far from the point has it on none of its faces)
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
                scratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_FACE] = float4(under, endGap - dot(under, end - state.position));
                code = (code & 0xFF00u) | HAIR_ROD_FACE_ADMITTED;
                ++count;
            }
            if (count > had)
            {
                scratch[heldSlot] = float4(0.0f, 0.0f, 0.0f, -(float)(code + 1u));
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
                // A held point the solve would pull off is first let slide, its normal kept: held in every direction, the
                // solve's reaction on it is no guide to whether it leaves the surface. One it would not pull off slides when
                // holding it takes more than static friction can: the slide its holding took back and the solve's move
                // along the surface, against mu_s times its normal reaction (the projection's and the solve's).
                const float3 along = movedPoint - contact.e0 * dot(movedPoint, contact.e0) - contact.e1 * dot(movedPoint, contact.e1);
                const float3 heldMove = heldRow.xyz;
                const bool slides = p.frictionSolve > 0.5f
                    ? overCone || releaseA || releaseB
                    : releaseA || releaseB || length(along - heldMove) > p.staticFriction * (state.guideBlend + HairContactReaction(wanted, contact));
                if (slides)
                {
                    released.slid = HairRodSetBit(released.slid, i);
                    ++releases;
                    if (p.frictionSolve > 0.5f)
                    {
                        scratch[frictionSlot] = float4(kinetic, frictionRow.w); // its kinetic friction for the next solves
                    }
                }
                releaseA = false;
                releaseB = false;
            }
            if (releaseA)
            {
                released.a = HairRodSetBit(released.a, i);
            }
            if (releaseB)
            {
                released.b = HairRodSetBit(released.b, i);
            }
            releases += (releaseA ? 1u : 0u) + (releaseB ? 1u : 0u);
        }
        const bool finite = all(movedPoint == movedPoint);
        float3 move = finite ? HairContactFilter(movedPoint, contact) + prescribed : zero3;
        // Friction through the solve (step S4e): kinetic friction only slows a slide. Where the solve's move with it takes a
        // sliding point back past where it was held, along the friction, friction is turned to oppose that slide: at most
        // stopping the point at its hold (static) or reversing the impulse (kinetic against the new slide).
        if (p.frictionSolve > 0.5f && HairRodBit(released.held, i) && HairRodBit(released.slid, i) && !HairRodBit(released.a, i) && heldRow.w > 1.5f)
        {
            const float size = length(frictionRow.xyz);
            if (size > 0.0f)
            {
                const float3 along = frictionRow.xyz / size;
                float3 slide = state.position + move - (state.position + heldRow.xyz);
                slide -= contact.e0 * dot(slide, contact.e0) + contact.e1 * dot(slide, contact.e1);
                const float past = dot(slide, along);
                if (past > 0.0f)
                {
                    move -= along * min(past, 2.0f * size);
                    ++overshoots;
                }
            }
        }
        // (With the drag in the mass, the normal reaction is what the weighted move took out, as the CPU's.)
        const float reaction = finite ? HairContactReaction(wanted, contact) * solveWeight : 0.0f;
        state.position += move;
        state.guideBlend += reaction;
        scratch[slot + 4u] = float4(move, reaction);
        if (traceRow != HAIR_INVALID_INDEX)
        {
            HairTraceStore(trace, traceRow + i * HAIR_SIM_TRACE_POINT_ROWS + 5u, float4(contact.e0, dot(movedPoint, contact.e0)));
            HairTraceStore(trace, traceRow + i * HAIR_SIM_TRACE_POINT_ROWS + 6u, lambda);
        }
        state.rigid = HairFollowRoot(follow, restPoint);
        state.previousRigid = HairFollowRoot(previousFollow, restPoint);
        state.scratch0 = 0.0f;
        state.scratch1 = 0.0f;
        state.solverSeconds = p.substepSeconds;
        state.guideState = 0u;
        guidePoints[base + i] = state;

        movedPoint = movedParent;
        movedParent = movedGrand;
        movedGrand = zero3;
        next2Grand = nextGrand;
        nextGrand = rows.grand;
        nearAfter = lNear;
        lambda2 = lambda1;
        lambda1 = lambda;
        restPoint = restParent;
        restParent = restGrand;
        xParent = xGrand;
    }
    return releases;
}

// Takes a solve's moves and normal reactions back (HairRodSolve left them in each point's fifth scratch row), and gives a
// point that is no longer held (it slides, or its contact was let go of) back the slide its holding took. With friction
// through the solve (`frictionSolve`, step S4e) the held move is kept, marked given back (w 2): the clamp of the sliding
// point's friction measures from it.
void HairRodUndoSolve(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, uint base, uint pointCount,
    HairRodReleased released, bool frictionSolve)
{
    for (uint i = 2u; i < pointCount; ++i)
    {
        const uint slot = HairRodScratchSlot(base + i);
        const float4 done = scratch[slot + 4u];
        float3 position = guidePoints[base + i].position - done.xyz;
        if (HairRodBit(released.held, i) && !HairRodHeld(released, i))
        {
            const float4 held = scratch[slot + HAIR_ROD_SCRATCH_HELD];
            if (!frictionSolve)
            {
                position -= held.xyz;
                scratch[slot + HAIR_ROD_SCRATCH_HELD] = float4(0.0f, 0.0f, 0.0f, 0.0f);
            }
            else if (held.w < 1.5f)
            {
                position -= held.xyz;
                scratch[slot + HAIR_ROD_SCRATCH_HELD] = float4(held.xyz, 2.0f);
            }
        }
        guidePoints[base + i].position = position;
        guidePoints[base + i].guideBlend -= done.w;
    }
}

// Each frame carried onto its segment as the points now are (time-parallel transport; the root's frame is the root's
// orientation `root` turned onto the first segment), so that the rows' frames are adapted: the twist row's holonomy is
// exact only then (docs/hair.md, "The rod solver").
void HairRodCarryFrames(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<float4> restPoints,
    uint restBase, uint base, uint pointCount, HairQuat root, float3 fallback)
{
    float3 restAt = restPoints[restBase].xyz;
    float3 at = guidePoints[base].position;
    for (uint k = 0u; k + 1u < pointCount; ++k)
    {
        const float3 restNext = restPoints[restBase + k + 1u].xyz;
        const float3 next = guidePoints[base + k + 1u].position;
        const float3 restDirection = HairSfNormalize(restNext - restAt, fallback);
        HairQuat frame = root;
        if (k != 0u)
        {
            frame = HairRodLoadFrame(frames, base + k, 0u);
        }
        const float3 direction = HairSfNormalizeOrTurned(next - at, frame, restDirection);
        // The root's frame is the root's orientation turned onto its segment; the others are carried.
        HairRodStoreFrame(frames, base + k, 0u, HairRodTransportFrame(frame, restDirection, direction));
        restAt = restNext;
        at = next;
    }
}

// The frames from the root along the strand as its rows hold it (slot 0: positions; slot 1: previous positions),
// parallel transported, with no twist: where a guide starts.
void HairRodResetFrames(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<float4> restPoints,
    uint restBase, uint base, uint pointCount, HairQuat root, float3 fallback, uint slot)
{
    float3 restBefore = restPoints[restBase].xyz;
    float3 restAt = restPoints[restBase + 1u].xyz;
    float3 before = slot == 0u ? guidePoints[base].position : guidePoints[base].previousPosition;
    float3 at = slot == 0u ? guidePoints[base + 1u].position : guidePoints[base + 1u].previousPosition;
    float3 restDirectionBefore = HairSfNormalize(restAt - restBefore, fallback);
    HairQuat frame = HairRodRootFrame(root, restDirectionBefore, HairSfNormalizeOrTurned(at - before, root, restDirectionBefore));
    HairRodStoreFrame(frames, base, slot, frame);
    for (uint k = 1u; k + 1u < pointCount; ++k)
    {
        const float3 restNext = restPoints[restBase + k + 1u].xyz;
        const float3 next = slot == 0u ? guidePoints[base + k + 1u].position : guidePoints[base + k + 1u].previousPosition;
        const float3 restDirection = HairSfNormalize(restNext - restAt, fallback);
        frame = HairRodNextFrame(frame, restDirectionBefore, restDirection,
            HairSfNormalizeOrTurned(next - at, frame, restDirectionBefore), 0.0f);
        HairRodStoreFrame(frames, base + k, slot, frame);
        restDirectionBefore = restDirection;
        restAt = restNext;
        at = next;
    }
}

// A frame carried to where its segment now is (time-parallel transport), and the segment's direction.
HairQuat HairRodCarried(RWStructuredBuffer<float4> frames, uint row, float3 restDirection, float3 from, float3 to, out float3 direction)
{
    const HairQuat frame = HairRodLoadFrame(frames, row, 0u);
    direction = HairSfNormalizeOrTurned(to - from, frame, restDirection);
    return HairRodTransportFrame(frame, restDirection, direction);
}

// Step S10c: the energy the frames' update minimizes (HairRodCpu.h's FramesEnergy), the points held: each frame k >= 1's
// bend of point k + 2 and each joint's guarded twist, for the frames as stored, each first turned about its segment by
// `share` times its turn of the last step (kept in its row's scratch1 by HairRodUpdateFrames).
float HairRodFramesEnergy(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<HairGuideRodRest> rests,
    StructuredBuffer<float4> restPoints, uint restBase, uint base, uint restRow, uint pointCount, HairRodParameters p, float3 fallback, float share)
{
    float energy = 0.0f;
    HairQuat before = HairRodLoadFrame(frames, base, 0u);
    float3 restAt = restPoints[restBase].xyz;
    float3 restNext = restPoints[restBase + 1u].xyz;
    float3 restDirectionBefore = HairSfNormalize(restNext - restAt, fallback);
    float3 xBefore = guidePoints[base].position;
    float3 xAt = guidePoints[base + 1u].position;
    for (uint k = 1u; k + 1u < pointCount; ++k)
    {
        restAt = restNext;
        restNext = restPoints[restBase + k + 1u].xyz;
        const float3 xNext = guidePoints[base + k + 1u].position;
        const float3 restDirection = HairSfNormalize(restNext - restAt, fallback);
        HairQuat frame = HairRodLoadFrame(frames, base + k, 0u);
        const float3 direction = HairSfNormalizeOrTurned(xNext - xAt, frame, restDirection);
        frame = HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction, guidePoints[base + k].scratch1 * share), frame));
        if (k + 2u < pointCount)
        {
            const float3 restOffset = (restPoints[restBase + k + 2u].xyz - restNext) * p.scale;
            const float compliance = HairRodBendComplianceOf(p.bendCompliance, length(restOffset), p.materialLength) / HairRodStiffness(rests[restRow + k + 2u]);
            const float3 goal = HairQuatRotate(frame, restOffset + HairRodRestShift(rests[restRow + k + 2u].bend, compliance, p.forceScale, length(restOffset)));
            energy += HairRodBendEnergy(direction, goal, guidePoints[base + k + 2u].position - xNext, length(restOffset), compliance);
        }
        const float segmentLength = length(restNext - restAt) * p.scale;
        const float twistCompliance = HairRodTwistCompliance(HairRodBendComplianceOf(p.bendCompliance, segmentLength, p.materialLength) / HairRodStiffness(rests[restRow + k + 1u]),
            p.twistRatio, segmentLength);
        const float coupling = HairRodFoldWeight(xAt - xBefore, xNext - xAt, HAIR_ROD_FOLD_GUARD_SMALL) / twistCompliance;
        const float residual = HairRodTwistAngle(before, restDirectionBefore, frame, restDirection, direction) -
            HairRodRestTwist(rests[restRow + k + 1u].twist * p.scale, twistCompliance, p.forceScale);
        energy += 0.5f * coupling * residual * residual;
        before = frame;
        restDirectionBefore = restDirection;
        xBefore = xAt;
        xAt = xNext;
    }
    return energy;
}

// The frames after a substep (HairRodCpu.h's UpdateFrames): each carried to its segment's new direction, then the
// frames' turns about their segments solved for with the points held, one Newton step of the energy over the turns
// (each joint's twist; the bend of the point whose goal each frame carries): a tridiagonal system eliminated from the
// tip (the pivots and reduced right sides kept in the rows' scratch0 and scratch1) and solved from the root. `exact`: the
// bend's exact curvature in the step (the solver's, since step S10c), not Gauss-Newton's (HairRodBendTwistLoad of the arc
// energy). Step S10c: each frame's turn is kept in its row's scratch1, and a step that turns a frame by more than
// HAIR_ROD_FRAMES_SEARCH_ABOVE and raises the frames' energy (HairRodFramesEnergy) is halved until it does not, up to
// HAIR_ROD_FRAMES_SEARCH_HALVINGS times. Returns the largest turn it made: the caller repeats it until that is small
// (torque equilibrium).
float HairRodUpdateFrames(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<HairGuideRodRest> rests,
    StructuredBuffer<float4> restPoints, uint restBase, uint base, uint restRow, uint pointCount, HairQuat root,
    HairRodParameters p, float3 fallback, bool exact, uint2 pins, inout uint energySweeps)
{
    // Step S7: a frame whose segment lies between pinned (or kinematic) points is held as the root's is: it does not turn.
    const uint last = pointCount - 2u; // the last frame
    float nextCoupling = 0.0f;
    float nextResidual = 0.0f;
    float nextPivot = 1.0f;
    float nextReduced = 0.0f;
    // Rest points and positions k-1 .. k+2, from the tip.
    float3 restAfter2 = float3(0.0f, 0.0f, 0.0f);
    float3 restAfter = restPoints[restBase + last + 1u].xyz;
    float3 restAt = restPoints[restBase + last].xyz;
    float3 xAfter2 = float3(0.0f, 0.0f, 0.0f);
    float3 xAfter = guidePoints[base + last + 1u].position;
    float3 xAt = guidePoints[base + last].position;
    // Step S12b: each frame is carried once in this sweep: frame k - 1 carried as the one before frame k is frame k - 1's in the next
    // step (the same arithmetic on the same values), and each frame carried is left in its row for the sweep from the root.
    float3 restDirection = HairSfNormalize(restAfter - restAt, fallback);
    float3 direction;
    HairQuat carried = HairRodCarried(frames, base + last, restDirection, xAt, xAfter, direction);
    uint k;
    for (k = last; k >= 1u; --k)
    {
        const float3 restBefore = restPoints[restBase + k - 1u].xyz;
        const float3 xBefore = guidePoints[base + k - 1u].position;
        const float3 restDirectionBefore = HairSfNormalize(restAt - restBefore, fallback);
        float3 directionBefore;
        HairQuat carriedBefore;
        if (k == 1u)
        {
            const float3 rootDirection = HairSfNormalizeOrTurned(xAt - xBefore, root, restDirectionBefore);
            carriedBefore = HairRodRootFrame(root, restDirectionBefore, rootDirection);
            directionBefore = rootDirection;
        }
        else
        {
            carriedBefore = HairRodCarried(frames, base + k - 1u, restDirectionBefore, xBefore, xAt, directionBefore);
        }
        HairRodTwistLoad load;
        load.force = 0.0f;
        load.stiffness = 0.0f;
        if (k + 2u < pointCount)
        {
            const float3 restOffset = (restAfter2 - restAfter) * p.scale;
            const float compliance = HairRodBendComplianceOf(p.bendCompliance, length(restOffset), p.materialLength) / HairRodStiffness(rests[restRow + k + 2u]);
            const float3 goal = HairQuatRotate(carried, restOffset + HairRodRestShift(rests[restRow + k + 2u].bend, compliance, p.forceScale,
                length(restOffset)));
            load = HairRodBendTwistLoad(direction, goal, xAfter2 - xAfter, length(restOffset), compliance, exact);
        }
        const float segmentLength = length(restAfter - restAt) * p.scale;
        const float twistCompliance = HairRodTwistCompliance(HairRodBendComplianceOf(p.bendCompliance, segmentLength, p.materialLength) / HairRodStiffness(rests[restRow + k + 1u]),
            p.twistRatio, segmentLength);
        // The joint's twist stiffness is times its fold weight (HairRodFoldWeight, step S4c).
        const float coupling = HairRodFoldWeight(xAt - xBefore, xAfter - xAt, HAIR_ROD_FOLD_GUARD_SMALL) / twistCompliance;
        const float residual = HairRodTwistAngle(carriedBefore, restDirectionBefore, carried, restDirection, direction) -
            HairRodRestTwist(rests[restRow + k + 1u].twist * p.scale, twistCompliance, p.forceScale);
        // Row k: (stiffness + b_k + b_{k+1}) d_k - b_k d_{k-1} - b_{k+1} d_{k+1} = force - b_k r_k + b_{k+1} r_{k+1}.
        const bool heldFrame = (k <= 1u || HairRodBit(pins, k)) && HairRodBit(pins, k + 1u);
        const float pivot = load.stiffness + coupling + nextCoupling + (heldFrame ? 1.0e30f : 0.0f) -
            (k < last ? nextCoupling * nextCoupling / nextPivot : 0.0f);
        const float reduced = load.force - coupling * residual + nextCoupling * nextResidual + (k < last ? nextCoupling * nextReduced / nextPivot : 0.0f);
        guidePoints[base + k].scratch0 = pivot;
        guidePoints[base + k].scratch1 = reduced;
        HairRodStoreFrame(frames, base + k, 0u, carried);
        carried = carriedBefore;
        direction = directionBefore;
        restDirection = restDirectionBefore;
        nextCoupling = coupling;
        nextResidual = residual;
        nextPivot = pivot;
        nextReduced = reduced;
        restAfter2 = restAfter;
        restAfter = restAt;
        restAt = restBefore;
        xAfter2 = xAfter;
        xAfter = xAt;
        xAt = xBefore;
    }

    // From the root: each frame's turn, and the frames written.
    float3 restBefore = restPoints[restBase].xyz;
    float3 restAt2 = restPoints[restBase + 1u].xyz;
    const float3 rootRest = HairSfNormalize(restAt2 - restBefore, fallback);
    HairRodStoreFrame(frames, base, 0u, HairRodRootFrame(root, rootRest,
        HairSfNormalizeOrTurned(guidePoints[base + 1u].position - guidePoints[base].position, root, rootRest)));
    float turn = 0.0f;
    float largest = 0.0f;
    for (k = 1u; k <= last; ++k)
    {
        const float3 restNext = restPoints[restBase + k + 1u].xyz;
        const float3 restDirectionAt = HairSfNormalize(restNext - restAt2, fallback);
        // (The sweep from the tip left the frame carried: its direction is the same but for a segment of no length.)
        const HairQuat carriedAt = HairRodLoadFrame(frames, base + k, 0u);
        const float3 directionAt = HairSfNormalizeOrTurned(guidePoints[base + k + 1u].position - guidePoints[base + k].position, carriedAt, restDirectionAt);
        const float segmentLength = length(restNext - restAt2) * p.scale;
        const float weight = HairRodFoldWeight(guidePoints[base + k].position - guidePoints[base + k - 1u].position,
            guidePoints[base + k + 1u].position - guidePoints[base + k].position, HAIR_ROD_FOLD_GUARD_SMALL);
        const float coupling = weight / HairRodTwistCompliance(HairRodBendComplianceOf(p.bendCompliance, segmentLength, p.materialLength) / HairRodStiffness(rests[restRow + k + 1u]),
            p.twistRatio, segmentLength);
        turn = (guidePoints[base + k].scratch1 + coupling * turn) / guidePoints[base + k].scratch0;
        turn = turn == turn ? turn : 0.0f;
        largest = max(largest, abs(turn));
        guidePoints[base + k].scratch1 = turn;
        HairRodStoreFrame(frames, base + k, 0u, HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(directionAt, turn), carriedAt)));
        restAt2 = restNext;
    }

    // The line search (step S10c): the frames are written at the full step; the energy before it is theirs turned back by
    // it, a smaller share theirs turned back by the rest.
    if (largest <= HAIR_ROD_FRAMES_SEARCH_ABOVE)
    {
        return largest;
    }
    const float before = HairRodFramesEnergy(guidePoints, frames, rests, restPoints, restBase, base, restRow, pointCount, p, fallback, -1.0f);
    float now = HairRodFramesEnergy(guidePoints, frames, rests, restPoints, restBase, base, restRow, pointCount, p, fallback, 0.0f);
    float share = 1.0f;
    energySweeps += 2u; // step S12b (measurement)
    for (uint halving = 0u; halving < HAIR_ROD_FRAMES_SEARCH_HALVINGS && now > before * (1.0f + HAIR_ROD_FRAMES_SEARCH_TOLERANCE); ++halving)
    {
        share *= 0.5f;
        ++energySweeps;
        now = HairRodFramesEnergy(guidePoints, frames, rests, restPoints, restBase, base, restRow, pointCount, p, fallback, share - 1.0f);
    }
    if (share < 1.0f)
    {
        float3 restFrom = restPoints[restBase + 1u].xyz;
        for (k = 1u; k <= last; ++k)
        {
            const float3 restTo = restPoints[restBase + k + 1u].xyz;
            HairQuat frame = HairRodLoadFrame(frames, base + k, 0u);
            const float3 direction = HairSfNormalize(guidePoints[base + k + 1u].position - guidePoints[base + k].position,
                HairQuatRotate(frame, HairSfNormalize(restTo - restFrom, fallback)));
            HairRodStoreFrame(frames, base + k, 0u, HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction, guidePoints[base + k].scratch1 * (share - 1.0f)), frame)));
            restFrom = restTo;
        }
    }
    return largest * share;
}

#endif // HAIR_ROD_HLSLI
