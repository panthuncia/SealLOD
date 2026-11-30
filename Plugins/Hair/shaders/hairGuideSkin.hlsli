#ifndef HAIR_GUIDE_SKIN_HLSLI
#define HAIR_GUIDE_SKIN_HLSLI

// Linear hair skinning with a rotation: how a strand point follows a guide. The evaluate pass uses it for render
// strands and the guide-level pass for guides that are not simulated, so the two cannot drift.
//
// Include after hairCommon.hlsli and after defining HAIR_GUIDE_POINTS (the descriptor index of the guide state). A
// shader that also writes the guide state defines HAIR_GUIDE_POINT_BUFFER as its RWStructuredBuffer type.

#ifndef HAIR_GUIDE_POINT_BUFFER
#define HAIR_GUIDE_POINT_BUFFER StructuredBuffer<HairGuidePoint>
#endif

// The rod solver's guides also have material frames (Hair.GuideFrames, hairRod.hlsli): a shader that skins to them
// defines HAIR_GUIDE_FRAMES (the descriptor index), and HAIR_GUIDE_FRAME_BUFFER when it writes them.
#ifndef HAIR_GUIDE_FRAME_BUFFER
#define HAIR_GUIDE_FRAME_BUFFER StructuredBuffer<float4>
#endif

#include "Hair/HairRodShared.h"
#include "Hair/HairInterpShared.h"

// A strand vertex this frame and in the previous one.
struct HairEvaluatedPoint
{
    float3 position;
    float3 previousPosition;
};

// One guide's part of a skinned point: the guide at curve parameter `parameter`, plus the point's rigid offset from the
// guide turned as the guide's tangent has turned from its rigid pose. Guides differ in point count, so they are sampled
// by parameter; the tangent is the central difference at the guide's points, interpolated, so the turn is continuous.
HairEvaluatedPoint HairSkinToGuide(uint guideBase, uint guideSegmentCount, float parameter, float3 rigid, float3 previousRigid)
{
    HAIR_GUIDE_POINT_BUFFER guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    const float along = parameter * (float)guideSegmentCount;
    const uint segment = min((uint)along, guideSegmentCount - 1u);
    const float share = along - (float)segment;
    const HairGuidePoint before = guidePoints[guideBase + max(segment, 1u) - 1u];
    const HairGuidePoint start = guidePoints[guideBase + segment];
    const HairGuidePoint end = guidePoints[guideBase + segment + 1u];
    const HairGuidePoint after = guidePoints[guideBase + min(segment + 2u, guideSegmentCount)];
    const float3 up = float3(0.0f, 1.0f, 0.0f);

    HairEvaluatedPoint skinned;
    const float3 rigidTangent = HairSafeNormalize(lerp(HairSafeNormalize(end.rigid - before.rigid, up),
        HairSafeNormalize(after.rigid - start.rigid, up), share), up);
    const float3 tangent = HairSafeNormalize(lerp(HairSafeNormalize(end.position - before.position, rigidTangent),
        HairSafeNormalize(after.position - start.position, rigidTangent), share), rigidTangent);
    skinned.position = lerp(start.position, end.position, share) +
        HairRotateBetween(rigidTangent, tangent, rigid - lerp(start.rigid, end.rigid, share));

    const float3 previousRigidTangent = HairSafeNormalize(lerp(HairSafeNormalize(end.previousRigid - before.previousRigid, up),
        HairSafeNormalize(after.previousRigid - start.previousRigid, up), share), up);
    const float3 previousTangent = HairSafeNormalize(
        lerp(HairSafeNormalize(end.previousPosition - before.previousPosition, previousRigidTangent),
            HairSafeNormalize(after.previousPosition - start.previousPosition, previousRigidTangent), share), previousRigidTangent);
    skinned.previousPosition = lerp(start.previousPosition, end.previousPosition, share) +
        HairRotateBetween(previousRigidTangent, previousTangent, previousRigid - lerp(start.previousRigid, end.previousRigid, share));
    return skinned;
}

// The same for a guide following a guide of the level below (hairGuideLevels.hlsl), with one difference: the turn is the
// smallest rotation of the chord from the guide's root to the sampled point, from its rigid pose to where it is, not of
// the tangent there. With the tangent, guides evaluated through three levels thrashed: on a wavy groom with only level 0
// simulated some moved 350 mm in a frame, against 12 mm with every guide simulated (30 mm on a straight groom); with
// the chord, 14 mm. A guide can be a fifth of a metre from its parent, and what it gets is the next level's parent. The
// likely cause: the tangent's turn carries no twist, so along a wavy parent it swings from side to side with the waves,
// which over such an offset puts waves of its own into the child, whose tangents then turn further than the parent's
// did. The chord is an integral of the curve, not a derivative: it turns slowly along the strand, and an error in a
// parent's points does not grow in its children.
HairEvaluatedPoint HairSkinToGuideChord(uint guideBase, uint guideSegmentCount, float parameter, float3 rigid, float3 previousRigid)
{
    HAIR_GUIDE_POINT_BUFFER guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    const float along = parameter * (float)guideSegmentCount;
    const uint segment = min((uint)along, guideSegmentCount - 1u);
    const float share = along - (float)segment;
    const HairGuidePoint root = guidePoints[guideBase];
    const HairGuidePoint start = guidePoints[guideBase + segment];
    const HairGuidePoint end = guidePoints[guideBase + segment + 1u];
    const float3 up = float3(0.0f, 1.0f, 0.0f);

    // At the root the chord has no length and both directions fall back to the same one: no turn.
    HairEvaluatedPoint skinned;
    const float3 guideRigid = lerp(start.rigid, end.rigid, share);
    const float3 guidePosition = lerp(start.position, end.position, share);
    const float3 rigidChord = HairSafeNormalize(guideRigid - root.rigid, up);
    const float3 chord = HairSafeNormalize(guidePosition - root.position, rigidChord);
    skinned.position = guidePosition + HairRotateBetween(rigidChord, chord, rigid - guideRigid);

    const float3 previousGuideRigid = lerp(start.previousRigid, end.previousRigid, share);
    const float3 previousGuidePosition = lerp(start.previousPosition, end.previousPosition, share);
    const float3 previousRigidChord = HairSafeNormalize(previousGuideRigid - root.previousRigid, up);
    const float3 previousChord = HairSafeNormalize(previousGuidePosition - root.previousPosition, previousRigidChord);
    skinned.previousPosition = previousGuidePosition +
        HairRotateBetween(previousRigidChord, previousChord, previousRigid - previousGuideRigid);
    return skinned;
}

#ifdef HAIR_GUIDE_FRAMES
// A rod guide's material frame at a curve parameter (groom rest space -> world), this frame's (slot 0) or the previous
// one's (slot 1): the frames are per segment, a point takes the mean of its two segments', and between points they are
// interpolated.
HairQuat HairGuideFrameAt(uint guideBase, uint guideSegmentCount, float parameter, uint slot)
{
    HAIR_GUIDE_FRAME_BUFFER frames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES];
    const float along = parameter * (float)guideSegmentCount;
    const uint segment = min((uint)along, guideSegmentCount - 1u);
    const float share = along - (float)segment;
    const float4 before = frames[2u * (guideBase + max(segment, 1u) - 1u) + slot];
    const float4 at = frames[2u * (guideBase + segment) + slot];
    const float4 after = frames[2u * (guideBase + min(segment + 1u, guideSegmentCount - 1u)) + slot];
    const HairQuat start = HairQuatNlerp(HairQuatMake(before.xyz, before.w), HairQuatMake(at.xyz, at.w), 0.5f);
    const HairQuat end = HairQuatNlerp(HairQuatMake(at.xyz, at.w), HairQuatMake(after.xyz, after.w), 0.5f);
    return HairQuatNlerp(start, end, share);
}

// Step S8b: a rod guide's joint turn at a curve parameter (HairInterpShared.h), per unit of parameter, this frame's (slot 0)
// or the previous one's (slot 1): joint k (point k) is frame k against frame k-1, a world rotation vector; the root and the
// tip have none, and between joints it is interpolated.
float3 HairGuideTurnAt(uint guideBase, uint guideSegmentCount, float parameter, uint slot)
{
    HAIR_GUIDE_FRAME_BUFFER frames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES];
    const float along = saturate(parameter) * (float)guideSegmentCount;
    const uint k = min((uint)along, guideSegmentCount);
    const float share = along - (float)k;
    float3 turn = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (uint j = 0u; j < 2u; ++j)
    {
        const uint joint = k + j;
        const float weight = j == 0u ? 1.0f - share : share;
        if (joint > 0u && joint < guideSegmentCount && weight > 0.0f)
        {
            const float4 before = frames[2u * (guideBase + joint - 1u) + slot];
            const float4 at = frames[2u * (guideBase + joint) + slot];
            turn += weight * HairPgiJointTurn(HairQuatMake(before.xyz, before.w), HairQuatMake(at.xyz, at.w));
        }
    }
    return turn * (float)guideSegmentCount;
}

// The root's orientation: groom rest space -> world (HairFollowRoot without position or scale; hairRod.hlsli's
// HairRodRootRotation).
HairQuat HairFollowRotation(HairRootFollow follow)
{
    return HairQuatFromColumns(mul(mul(follow.restBasis, float3(1.0f, 0.0f, 0.0f)), follow.basis),
        mul(mul(follow.restBasis, float3(0.0f, 1.0f, 0.0f)), follow.basis), mul(mul(follow.restBasis, float3(0.0f, 0.0f, 1.0f)), follow.basis));
}

// A world-space vector in the groom's rest orientation, under a root's frame (HairFollowRoot's rotation, inverted).
float3 HairFollowToRest(HairRootFollow follow, float3 v)
{
    return mul(mul(follow.basis, v), follow.restBasis);
}

// HairSkinToGuide for a rod guide: the point's rigid offset from the guide, in the groom's rest orientation, turned by
// the guide's material frame there, which carries the guide's twist as well as its bend (the smallest rotation of the
// tangent carries no twist, so curls of render strands did not turn with a guide that twisted). The offset is taken
// back to rest orientation through the strand's own root frame.
HairEvaluatedPoint HairSkinToGuideFrames(uint guideBase, uint guideSegmentCount, float parameter, float3 rigid, float3 previousRigid,
    HairRootFollow follow, HairRootFollow previousFollow)
{
    HAIR_GUIDE_POINT_BUFFER guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    const float along = parameter * (float)guideSegmentCount;
    const uint segment = min((uint)along, guideSegmentCount - 1u);
    const float share = along - (float)segment;
    const HairGuidePoint start = guidePoints[guideBase + segment];
    const HairGuidePoint end = guidePoints[guideBase + segment + 1u];

    HairEvaluatedPoint skinned;
    skinned.position = lerp(start.position, end.position, share) + HairQuatRotate(HairGuideFrameAt(guideBase, guideSegmentCount, parameter, 0u),
        HairFollowToRest(follow, rigid - lerp(start.rigid, end.rigid, share)));
    skinned.previousPosition = lerp(start.previousPosition, end.previousPosition, share) +
        HairQuatRotate(HairGuideFrameAt(guideBase, guideSegmentCount, parameter, 1u),
            HairFollowToRest(previousFollow, previousRigid - lerp(start.previousRigid, end.previousRigid, share)));
    return skinned;
}
#endif

#endif // HAIR_GUIDE_SKIN_HLSLI
