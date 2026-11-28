#ifndef HAIR_SAG_FREE_HLSLI
#define HAIR_SAG_FREE_HLSLI

// The sagfree solver's combined solve (HairSimFrameGPU::solver HAIR_SOLVER_SAGFREE), called by hairSimulate.hlsl once
// a substep, between the integration and the collide-and-stretch passes. HairSagFreeShared.h holds the constraint rows
// and the block arithmetic, the same text HairCoreTests runs on the CPU.
//
// Every point i >= 2 has three rows: the two of its bend constraint (across the goal direction its rest offset from
// its parent, turned with the parent segment, gives) and the stretch row of segment (i-1, i). Points up to two apart
// share constraints, so (J J^T + alpha~) dlambda = -C is block pentadiagonal with 3x3 blocks, and one sweep from the root
// factors it (block Cholesky) and one from the tip solves it and moves the points: bend and stretch of the whole strand
// at once, exactly for the linearized system. The rest state (HairGuideRest, from the builder's sag-free solve) moves
// each rest offset by bend compliance times its rest multiplier, and shortens each rest length by the stretch rows'
// compliance times its rest tension, so the groomed shape is the step's fixed point under the build gravity.
//
// Between the sweeps a point's factors live in its own guide row, in the fields the solver rewrites before anyone
// reads them (L(i, i-1) in scratch0, scratch1, guideBlend, guideState, previousRigid and rigid.xy; L_ii's last entry in
// rigid.z), and in two float4 of Hair.SimScratch (the forward solution and the rest of L_ii). The back sweep puts rigid
// and previousRigid back from the rest points.

#include "Hair/HairSagFreeShared.h"

// A groom-space vector in the root frame's orientation (HairFollowRoot without position or scale).
float3 HairSagFreeTurnToWorld(HairRootFollow follow, float3 v)
{
    return mul(mul(follow.restBasis, v), follow.basis);
}

HairSolveRows HairSagFreeRows(HairRootFollow follow, HairGuideRest rest, float shiftScale, float lengthScale, float3 x, float3 parent,
    float3 grand, float3 rigid, float3 rigidParent, float3 rigidGrand)
{
    return HairMakeSolveRows(x, parent, grand, rigid, rigidParent, rigidGrand, HairSagFreeTurnToWorld(follow, rest.bend) * shiftScale,
        rest.tension * lengthScale, follow.basis[2]);
}

// compliance: the rows' alpha~ (bend, bend, stretch), already over the substep's length squared. shiftScale is bend
// compliance times gravity over the build gravity, lengthScale the stretch rows' compliance times the same.
void HairSagFreeSolve(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, StructuredBuffer<HairGuideRest> rests,
    StructuredBuffer<HairPackedPoint> points, HairClusterHeader cluster, uint restBase, uint base, uint restRow, uint pointCount,
    HairRootFollow follow, HairRootFollow previousFollow, float3 compliance, float shiftScale, float lengthScale)
{
    const HairBlock3 complianceBlock = HairBlockDiagonal(compliance);
    const HairBlock3 zeroBlock = HairBlockDiagonal(float3(0.0f, 0.0f, 0.0f));

    // From the root: rows, blocks, factors.
    HairBlock3 previousPoint = zeroBlock;  // point i-1's rows at itself
    HairBlock3 previousParent = zeroBlock; // ... at its parent (i-2)
    HairBlock3 previous2Point = zeroBlock; // point i-2's rows at itself
    HairBlock3 lDiag1 = HairBlockDiagonal(float3(1.0f, 1.0f, 1.0f));
    HairBlock3 lDiag2 = lDiag1;
    HairBlock3 lBefore1 = zeroBlock;
    float3 y1 = float3(0.0f, 0.0f, 0.0f);
    float3 y2 = float3(0.0f, 0.0f, 0.0f);
    float3 x2 = guidePoints[base].position;
    float3 x1 = guidePoints[base + 1u].position;
    float3 rigid2 = guidePoints[base].rigid;
    float3 rigid1 = guidePoints[base + 1u].rigid;
    uint i;
    for (i = 2u; i < pointCount; ++i)
    {
        HairGuidePoint state = guidePoints[base + i];
        const HairSolveRows rows = HairSagFreeRows(follow, rests[restRow + i], shiftScale, lengthScale, state.position, x1, x2, state.rigid, rigid1, rigid2);
        HairBlock3 diagonal = HairBlockAdd(HairBlockOuter(rows.own, rows.own), complianceBlock);
        HairBlock3 nearBlock = zeroBlock;
        HairBlock3 farBlock = zeroBlock;
        if (i >= 3u)
        {
            diagonal = HairBlockAdd(diagonal, HairBlockOuter(rows.parent, rows.parent));
            nearBlock = HairBlockOuter(rows.parent, previousPoint);
        }
        if (i >= 4u)
        {
            diagonal = HairBlockAdd(diagonal, HairBlockOuter(rows.grand, rows.grand));
            nearBlock = HairBlockAdd(nearBlock, HairBlockOuter(rows.grand, previousParent));
            farBlock = HairBlockOuter(rows.grand, previous2Point);
        }
        HairBlock3 lNear;
        HairBlock3 lDiag;
        float3 y;
        HairFactorRow(diagonal, nearBlock, farBlock, float3(0.0f, 0.0f, 0.0f) - rows.value, lDiag1, lBefore1, y1, lDiag2, y2, lNear, lDiag, y);

        x2 = x1;
        x1 = state.position;
        rigid2 = rigid1;
        rigid1 = state.rigid;
        state.scratch0 = lNear.r0.x;
        state.scratch1 = lNear.r0.y;
        state.guideBlend = lNear.r0.z;
        state.guideState = asuint(lNear.r1.x);
        state.previousRigid = float3(lNear.r1.y, lNear.r1.z, lNear.r2.x);
        state.rigid = float3(lNear.r2.y, lNear.r2.z, lDiag.r2.z);
        guidePoints[base + i] = state;
        scratch[2u * (base + i)] = float4(y, lDiag.r0.x);
        scratch[2u * (base + i) + 1u] = float4(lDiag.r1.x, lDiag.r1.y, lDiag.r2.x, lDiag.r2.y);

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
    float3 movedPoint = float3(0.0f, 0.0f, 0.0f);  // point i's move so far
    float3 movedParent = float3(0.0f, 0.0f, 0.0f); // i-1's
    float3 movedGrand = float3(0.0f, 0.0f, 0.0f);  // i-2's
    float3 lambda1 = float3(0.0f, 0.0f, 0.0f);
    float3 lambda2 = float3(0.0f, 0.0f, 0.0f);
    HairBlock3 nextGrand = zeroBlock;  // point i+1's rows at its grandparent (i-1)
    HairBlock3 next2Grand = zeroBlock; // point i+2's rows at i
    HairBlock3 nearAfter = zeroBlock;  // L(i+1, i)
    const uint last = pointCount - 1u;
    float3 restPoint = HairDecodePointPosition(cluster, points[restBase + last]);
    float3 restParent = HairDecodePointPosition(cluster, points[restBase + last - 1u]);
    float3 rigidPoint = HairFollowRoot(follow, restPoint);
    float3 rigidParent = last - 1u >= 2u ? HairFollowRoot(follow, restParent) : guidePoints[base + last - 1u].rigid;
    float3 xParent = guidePoints[base + last - 1u].position;
    for (i = last; i >= 2u; --i)
    {
        HairGuidePoint state = guidePoints[base + i];
        const float3 restGrand = HairDecodePointPosition(cluster, points[restBase + i - 2u]);
        const float3 rigidGrand = i >= 4u ? HairFollowRoot(follow, restGrand) : guidePoints[base + i - 2u].rigid;
        const float3 xGrand = guidePoints[base + i - 2u].position;
        const HairSolveRows rows = HairSagFreeRows(follow, rests[restRow + i], shiftScale, lengthScale, state.position, xParent, xGrand,
            rigidPoint, rigidParent, rigidGrand);
        const float4 s0 = scratch[2u * (base + i)];
        const float4 s1 = scratch[2u * (base + i) + 1u];
        HairBlock3 lDiag;
        lDiag.r0 = float3(s0.w, 0.0f, 0.0f);
        lDiag.r1 = float3(s1.x, s1.y, 0.0f);
        lDiag.r2 = float3(s1.z, s1.w, state.rigid.z);
        HairBlock3 lNear;
        lNear.r0 = float3(state.scratch0, state.scratch1, state.guideBlend);
        lNear.r1 = float3(asfloat(state.guideState), state.previousRigid.x, state.previousRigid.y);
        lNear.r2 = float3(state.previousRigid.z, state.rigid.x, state.rigid.y);
        const HairBlock3 farAfterT = HairBlockTranspose(HairBlockOuter(next2Grand, rows.own)); // zero until i + 2 is a point
        const float3 lambda = HairBackRow(lDiag, s0.xyz, nearAfter, lambda1, farAfterT, lambda2);
        movedPoint += HairBlockApply(HairBlockTranspose(rows.own), lambda);
        if (i >= 3u)
        {
            movedParent += HairBlockApply(HairBlockTranspose(rows.parent), lambda);
        }
        if (i >= 4u)
        {
            movedGrand += HairBlockApply(HairBlockTranspose(rows.grand), lambda);
        }

        // A guard, not part of the solve: a point moves at most half its segment's rest length in one solve (a
        // linearization far from where it holds, or a factor that went bad, cannot throw a strand apart).
        const float limit = 0.5f * length(rigidPoint - rigidParent);
        const float moved = length(movedPoint);
        state.position += moved > limit ? movedPoint * (limit / moved) : (moved == moved ? movedPoint : float3(0.0f, 0.0f, 0.0f));
        state.rigid = rigidPoint;
        state.previousRigid = HairFollowRoot(previousFollow, restPoint);
        state.scratch0 = 0.0f;
        state.scratch1 = 0.0f;
        state.guideBlend = 0.0f;
        state.guideState = 0u;
        guidePoints[base + i] = state;

        movedPoint = movedParent;
        movedParent = movedGrand;
        movedGrand = float3(0.0f, 0.0f, 0.0f);
        next2Grand = nextGrand;
        nextGrand = rows.grand;
        nearAfter = lNear;
        lambda2 = lambda1;
        lambda1 = lambda;
        restPoint = restParent;
        restParent = restGrand;
        rigidPoint = rigidParent;
        rigidParent = rigidGrand;
        xParent = xGrand;
    }
}

#endif // HAIR_SAG_FREE_HLSLI
