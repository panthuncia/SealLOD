#ifndef HAIR_COSSERAT_HLSLI
#define HAIR_COSSERAT_HLSLI

// The cosserat solver (HairSimFrameGPU::solver HAIR_SOLVER_COSSERAT), called by hairSimulate.hlsl: Stable Cosserat Rods
// (Hsu, Wang, Wu and Yuksel, SIGGRAPH 2025). HairCosseratShared.h holds the arithmetic (and the MIT notice of the
// authors' CPU reference it is derived from), the same text HairCoreTests runs on the CPU (tests/HairCosseratCpu.h);
// docs/hair.md, "The Cosserat solver", has the model.
//
// A guide's points and a quaternion per segment (Hair.GuideFrames, as the rod's: groom rest space -> world). A substep,
// after the rod's integration and the optional shape pull: `cosseratIterations` sweeps, each of positions (every free
// point's local Newton step on its inertia and its two segments' stretch and shear, then out of the colliders with Coulomb
// friction against the collider's material point; root to tip, the next sweep tip to root) and then of orientations
// (every free segment's closed form, root to tip). One thread per guide, so the sweeps are Gauss-Seidel along the strand.
// Then hairSimulate.hlsl's collide-and-stretch passes (cosseratStretchPasses of them) and its last collision.
//
// Hair.SimScratch rows of a guide row, the cosserat solver's own (HAIR_COSSERAT_SCRATCH_*): its rest state, written at
// the frame's start (HairCosseratPrepareRest), the substep's inertial target and its last velocity.

#include "Hair/HairCosseratShared.h"

#define HAIR_COSSERAT_SCRATCH_STRIDE 5u // Hair.SimScratch's float4 a guide row (the rod's HAIR_ROD_SCRATCH_STRIDE)
#define HAIR_COSSERAT_SCRATCH_DIRECTOR 0u // segment k's director in groom space (e_k - sigma_k), w its rest length (world)
#define HAIR_COSSERAT_SCRATCH_JOINT 1u    // joint k's rest quaternion (segments k and k+1)
#define HAIR_COSSERAT_SCRATCH_TARGET 2u   // the point's inertial target y this substep, w the share of gravity its start took
#define HAIR_COSSERAT_SCRATCH_VELOCITY 3u // the point's velocity at the last substep's start (the adaptive start's)

uint HairCosseratSlot(uint row, uint slot)
{
    return HAIR_COSSERAT_SCRATCH_STRIDE * row + slot;
}

// The rest state of a guide, from the tip (HairCosseratCpu.h's CosseratRestOf): each segment's director with its prestress
// and rest length, and each joint's rest quaternion. `sagFree` false: the plain rest state (no prestress, identity joints).
void HairCosseratPrepareRest(RWStructuredBuffer<float4> scratch, StructuredBuffer<HairPackedPoint> points, HairClusterHeader cluster,
    uint restBase, uint base, uint pointCount, float scale, float gravityScale, float bendStiffness, float ratio, bool sagFree, float3 fallback)
{
    const float3 gravity = float3(0.0f, -9.81f * gravityScale, 0.0f); // kRodBuildGravity along the groom's -Y
    float held = 0.0f;
    float3 moment = float3(0.0f, 0.0f, 0.0f);
    float3 restAfter = HairDecodePointPosition(cluster, points[restBase + pointCount - 1u]);
    float3 restAt = HairDecodePointPosition(cluster, points[restBase + pointCount - 2u]);
    float lengthAfter = 0.0f; // segment k+1's
    for (uint k = pointCount - 2u; ; --k)
    {
        const float3 offset = (restAfter - restAt) * scale;
        const float segmentLength = max(length(offset), 1.0e-9f);
        const float3 direction = HairSfNormalize(offset, fallback);
        float3 sigma = float3(0.0f, 0.0f, 0.0f);
        if (k >= 1u)
        {
            held += 0.5f * (segmentLength + lengthAfter); // point k+1's mass
            const float stretch = HairCosseratStretchStiffness(bendStiffness, ratio, segmentLength);
            if (sagFree)
            {
                sigma = HairCosseratRestSigma(gravity, held, stretch);
                moment = HairCosseratRestMoment(moment, direction, sigma, stretch, segmentLength);
            }
        }
        scratch[HairCosseratSlot(base + k, HAIR_COSSERAT_SCRATCH_DIRECTOR)] = float4(direction - sigma, segmentLength);
        if (k == 0u)
        {
            break;
        }
        // Joint k-1, between segment k-1 and this one.
        const float3 restBefore = HairDecodePointPosition(cluster, points[restBase + k - 1u]);
        const float lengthBefore = max(length((restAt - restBefore) * scale), 1.0e-9f);
        const float jointStiffness = HairCosseratJointStiffness(bendStiffness, lengthBefore, segmentLength);
        HairQuat joint = HairQuatIdentity();
        if (sagFree)
        {
            joint = HairCosseratRestJoint(moment, jointStiffness);
            moment = joint.v * jointStiffness; // a capped joint passes on what it holds
        }
        scratch[HairCosseratSlot(base + k - 1u, HAIR_COSSERAT_SCRATCH_JOINT)] = float4(joint.v, joint.w);
        lengthAfter = segmentLength;
        restAfter = restAt;
        restAt = restBefore;
    }
}

// One point's position step (vbd.cpp's local Newton step): its inertia toward the target y and the stretch and shear of the
// segments before it (from xBefore, director dBefore, rest length lBefore) and after it (to xAfter; lAfter 0: the tip has
// none), then out of the colliders. The local problem's Hessian is a multiple of the identity, so its minimizer outside a
// collider is the free minimizer projected onto the surface; how far it went is the normal force over the stiffness,
// which bounds the friction (HairRodFrictionMove) in the same units.
float3 HairCosseratPointStep(RWStructuredBuffer<HairGuidePoint> guidePoints, uint row, float3 x, float3 target, float3 xBefore, float3 dBefore,
    float lBefore, float3 xAfter, float3 dAfter, float lAfter, float inverseStepSquared, float bendStiffness, float ratio,
    HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE], uint colliderCount, float frameShare, float margin, HairColliderFrame colliderFrames[2],
    uint substepCount, float staticFriction, float kineticFriction)
{
    float stiffness = 0.5f * (lBefore + lAfter) * inverseStepSquared;
    float3 force = (target - x) * stiffness;
    const float stretchBefore = HairCosseratStretchStiffness(bendStiffness, ratio, lBefore);
    force += HairCosseratStretchForce(xBefore, x, dBefore, lBefore, stretchBefore, -1.0f);
    stiffness += stretchBefore / lBefore;
    if (lAfter > 0.0f)
    {
        const float stretchAfter = HairCosseratStretchStiffness(bendStiffness, ratio, lAfter);
        force += HairCosseratStretchForce(x, xAfter, dAfter, lAfter, stretchAfter, 1.0f);
        stiffness += stretchAfter / lAfter;
    }
    float3 moved = x + force / stiffness;
    float reaction = 0.0f;
    float3 contactNormal = float3(0.0f, 0.0f, 0.0f);
    uint contactFrame = HAIR_COLLIDER_FRAME_ENTITY;
    for (uint c = 0u; c < colliderCount; ++c)
    {
        const HairColliderMotion motion = motions[c];
        float3 nearest;
        float parameter;
        const float radius = motion.radius + margin;
        const float gap = HairCapsuleDistance(moved, lerp(motion.a0, motion.a1, frameShare), lerp(motion.b0, motion.b1, frameShare), radius, nearest, parameter);
        if (gap < 0.0f)
        {
            const float3 normal = HairSafeNormalize(moved - nearest, float3(0.0f, 1.0f, 0.0f));
            moved = nearest + normal * radius;
            reaction -= gap;
            contactFrame = dot(contactNormal, contactNormal) == 0.0f ? motion.frame : contactFrame;
            contactNormal = dot(contactNormal, contactNormal) == 0.0f ? normal : contactNormal;
        }
    }
    if (reaction > 0.0f)
    {
        const float3 relative = moved - guidePoints[row].solverPrevious - HairColliderSurfaceStep(colliderFrames[contactFrame], moved, substepCount);
        moved += HairRodFrictionMove(relative, contactNormal, reaction, staticFriction, kineticFriction);
    }
    return all(moved == moved) ? moved : x;
}

// One sweep of positions, root to tip or (`down`) tip to root, each point seeing its neighbours as the sweep left them
// (Gauss-Seidel). What a step needs of its neighbours is carried to the next in registers.
void HairCosseratPositions(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, RWStructuredBuffer<float4> frames,
    uint base, uint pointCount, float inverseStepSquared, float bendStiffness, float ratio, HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE],
    uint colliderCount, float frameShare, float margin, HairColliderFrame colliderFrames[2], uint substepCount, float staticFriction, float kineticFriction,
    bool down)
{
    const float3 zero = float3(0.0f, 0.0f, 0.0f);
    if (!down)
    {
        float3 xBefore = guidePoints[base + 1u].position;
        float4 restBefore = scratch[HairCosseratSlot(base + 1u, HAIR_COSSERAT_SCRATCH_DIRECTOR)];
        float3 dBefore = HairQuatRotate(HairRodLoadFrame(frames, base + 1u, 0u), restBefore.xyz);
        float3 xAt = guidePoints[base + 2u].position;
        for (uint i = 2u; i < pointCount; ++i)
        {
            const bool last = i + 1u == pointCount;
            const float4 restAfter = last ? float4(zero, 0.0f) : scratch[HairCosseratSlot(base + i, HAIR_COSSERAT_SCRATCH_DIRECTOR)];
            const float3 dAfter = last ? zero : HairQuatRotate(HairRodLoadFrame(frames, base + i, 0u), restAfter.xyz);
            const float3 xAfter = last ? zero : guidePoints[base + i + 1u].position;
            const float3 target = scratch[HairCosseratSlot(base + i, HAIR_COSSERAT_SCRATCH_TARGET)].xyz;
            const float3 x = HairCosseratPointStep(guidePoints, base + i, xAt, target, xBefore, dBefore, restBefore.w, xAfter, dAfter, restAfter.w,
                inverseStepSquared, bendStiffness, ratio, motions, colliderCount, frameShare, margin, colliderFrames, substepCount, staticFriction, kineticFriction);
            guidePoints[base + i].position = x;
            xBefore = x;
            dBefore = dAfter;
            restBefore = restAfter;
            xAt = xAfter;
        }
    }
    else
    {
        float3 xAfter = zero;
        float3 dAfter = zero;
        float lAfter = 0.0f;
        float3 xAt = guidePoints[base + pointCount - 1u].position;
        for (uint i = pointCount - 1u; i >= 2u; --i)
        {
            const float4 restBefore = scratch[HairCosseratSlot(base + i - 1u, HAIR_COSSERAT_SCRATCH_DIRECTOR)];
            const float3 dBefore = HairQuatRotate(HairRodLoadFrame(frames, base + i - 1u, 0u), restBefore.xyz);
            const float3 xBefore = guidePoints[base + i - 1u].position;
            const float3 target = scratch[HairCosseratSlot(base + i, HAIR_COSSERAT_SCRATCH_TARGET)].xyz;
            const float3 x = HairCosseratPointStep(guidePoints, base + i, xAt, target, xBefore, dBefore, restBefore.w, xAfter, dAfter, lAfter,
                inverseStepSquared, bendStiffness, ratio, motions, colliderCount, frameShare, margin, colliderFrames, substepCount, staticFriction, kineticFriction);
            guidePoints[base + i].position = x;
            xAfter = x;
            dAfter = dBefore;
            lAfter = restBefore.w;
            xAt = xBefore;
        }
    }
}

// One sweep of orientations, root to tip: segment 0's frame is the root's (`root`, turned onto its segment). Each frame's
// neighbours, joints and lengths are carried to the next step in registers.
void HairCosseratOrientations(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, RWStructuredBuffer<float4> frames,
    uint base, uint pointCount, float bendStiffness, float ratio, HairQuat root, float3 fallback)
{
    const float4 restRoot = scratch[HairCosseratSlot(base, HAIR_COSSERAT_SCRATCH_DIRECTOR)];
    const float3 x0 = guidePoints[base].position;
    float3 x1 = guidePoints[base + 1u].position;
    const float3 rootRest = normalize(restRoot.xyz);
    HairQuat before = HairRodRootFrame(root, rootRest, HairSfNormalize(x1 - x0, HairQuatRotate(root, rootRest)));
    HairRodStoreFrame(frames, base, 0u, before);
    float lengthBefore = restRoot.w;
    float4 restAt = scratch[HairCosseratSlot(base + 1u, HAIR_COSSERAT_SCRATCH_DIRECTOR)];
    HairQuat frameAt = HairRodLoadFrame(frames, base + 1u, 0u);
    float4 jointBefore = scratch[HairCosseratSlot(base, HAIR_COSSERAT_SCRATCH_JOINT)];
    for (uint k = 1u; k + 1u < pointCount; ++k)
    {
        const float3 x2 = guidePoints[base + k + 1u].position;
        const bool ahead = k + 2u < pointCount;
        const float4 frameAheadRow = ahead ? frames[2u * (base + k + 1u)] : float4(0.0f, 0.0f, 0.0f, 1.0f);
        const HairQuat frameAhead = HairQuatMake(frameAheadRow.xyz, frameAheadRow.w);
        const float4 jointAhead = ahead ? scratch[HairCosseratSlot(base + k, HAIR_COSSERAT_SCRATCH_JOINT)] : float4(0.0f, 0.0f, 0.0f, 1.0f);
        const float4 restAhead = ahead ? scratch[HairCosseratSlot(base + k + 1u, HAIR_COSSERAT_SCRATCH_DIRECTOR)] : float4(0.0f, 0.0f, 0.0f, 0.0f);
        HairQuat b = HairCosseratBendPull(before, HairQuatMake(jointBefore.xyz, jointBefore.w), false, frameAt,
            HairCosseratJointStiffness(bendStiffness, lengthBefore, restAt.w));
        if (ahead)
        {
            const HairQuat pull = HairCosseratBendPull(frameAhead, HairQuatMake(jointAhead.xyz, jointAhead.w), true, frameAt,
                HairCosseratJointStiffness(bendStiffness, restAt.w, restAhead.w));
            b = HairQuatMake(b.v + pull.v, b.w + pull.w);
        }
        const float stretch = HairCosseratStretchStiffness(bendStiffness, ratio, restAt.w);
        const HairQuat q = HairCosseratFrame((x2 - x1) * (-2.0f * stretch), restAt.xyz, b, frameAt, 0);
        HairRodStoreFrame(frames, base + k, 0u, q);
        before = q;
        lengthBefore = restAt.w;
        x1 = x2;
        frameAt = frameAhead;
        jointBefore = jointAhead;
        restAt = restAhead;
    }
}
// One segment's orientation in closed form (k >= 1), everything read from memory: the fused sweep's.
void HairCosseratFrameAt(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, RWStructuredBuffer<float4> frames,
    uint base, uint pointCount, uint k, float bendStiffness, float ratio)
{
    const float4 restAt = scratch[HairCosseratSlot(base + k, HAIR_COSSERAT_SCRATCH_DIRECTOR)];
    const float lengthBefore = scratch[HairCosseratSlot(base + k - 1u, HAIR_COSSERAT_SCRATCH_DIRECTOR)].w;
    const HairQuat frame = HairRodLoadFrame(frames, base + k, 0u);
    const float4 jointBefore = scratch[HairCosseratSlot(base + k - 1u, HAIR_COSSERAT_SCRATCH_JOINT)];
    HairQuat b = HairCosseratBendPull(HairRodLoadFrame(frames, base + k - 1u, 0u), HairQuatMake(jointBefore.xyz, jointBefore.w), false, frame,
        HairCosseratJointStiffness(bendStiffness, lengthBefore, restAt.w));
    if (k + 2u < pointCount)
    {
        const float4 jointAhead = scratch[HairCosseratSlot(base + k, HAIR_COSSERAT_SCRATCH_JOINT)];
        const float lengthAhead = scratch[HairCosseratSlot(base + k + 1u, HAIR_COSSERAT_SCRATCH_DIRECTOR)].w;
        const HairQuat pull = HairCosseratBendPull(HairRodLoadFrame(frames, base + k + 1u, 0u), HairQuatMake(jointAhead.xyz, jointAhead.w), true, frame,
            HairCosseratJointStiffness(bendStiffness, restAt.w, lengthAhead));
        b = HairQuatMake(b.v + pull.v, b.w + pull.w);
    }
    const float stretch = HairCosseratStretchStiffness(bendStiffness, ratio, restAt.w);
    const float3 v = (guidePoints[base + k + 1u].position - guidePoints[base + k].position) * (-2.0f * stretch);
    HairRodStoreFrame(frames, base + k, 0u, HairCosseratFrame(v, restAt.xyz, b, frame, 0));
}

// HAIR_COSSERAT_FLAG_FUSED: one sweep an iteration over both, each point's step followed by the orientation of the segment
// it closes (Gauss-Seidel over positions and orientations together; root to tip, the next tip to root).
void HairCosseratFusedSweep(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, RWStructuredBuffer<float4> frames,
    uint base, uint pointCount, float inverseStepSquared, float bendStiffness, float ratio, HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE],
    uint colliderCount, float frameShare, float margin, HairColliderFrame colliderFrames[2], uint substepCount, float staticFriction, float kineticFriction,
    bool down, HairQuat root)
{
    const float4 restRoot = scratch[HairCosseratSlot(base, HAIR_COSSERAT_SCRATCH_DIRECTOR)];
    const float3 rootRest = normalize(restRoot.xyz);
    HairRodStoreFrame(frames, base, 0u, HairRodRootFrame(root, rootRest,
        HairSfNormalize(guidePoints[base + 1u].position - guidePoints[base].position, HairQuatRotate(root, rootRest))));
    for (uint step = 2u; step < pointCount; ++step)
    {
        const uint i = down ? pointCount + 1u - step : step;
        const bool last = i + 1u == pointCount;
        const float4 restBefore = scratch[HairCosseratSlot(base + i - 1u, HAIR_COSSERAT_SCRATCH_DIRECTOR)];
        const float4 restAfter = last ? float4(0.0f, 0.0f, 0.0f, 0.0f) : scratch[HairCosseratSlot(base + i, HAIR_COSSERAT_SCRATCH_DIRECTOR)];
        const float3 dBefore = HairQuatRotate(HairRodLoadFrame(frames, base + i - 1u, 0u), restBefore.xyz);
        const float3 dAfter = last ? float3(0.0f, 0.0f, 0.0f) : HairQuatRotate(HairRodLoadFrame(frames, base + i, 0u), restAfter.xyz);
        const float3 xAfter = last ? float3(0.0f, 0.0f, 0.0f) : guidePoints[base + i + 1u].position;
        const float3 x = HairCosseratPointStep(guidePoints, base + i, guidePoints[base + i].position,
            scratch[HairCosseratSlot(base + i, HAIR_COSSERAT_SCRATCH_TARGET)].xyz, guidePoints[base + i - 1u].position, dBefore, restBefore.w, xAfter,
            dAfter, restAfter.w, inverseStepSquared, bendStiffness, ratio, motions, colliderCount, frameShare, margin, colliderFrames, substepCount,
            staticFriction, kineticFriction);
        guidePoints[base + i].position = x;
        if (!down)
        {
            HairCosseratFrameAt(guidePoints, scratch, frames, base, pointCount, i - 1u, bendStiffness, ratio);
        }
        else if (!last)
        {
            HairCosseratFrameAt(guidePoints, scratch, frames, base, pointCount, i, bendStiffness, ratio);
        }
    }
    if (down)
    {
        HairCosseratFrameAt(guidePoints, scratch, frames, base, pointCount, 1u, bendStiffness, ratio);
    }
}
#endif // HAIR_COSSERAT_HLSLI
