#ifndef HAIR_COLLIDERS_HLSLI
#define HAIR_COLLIDERS_HLSLI

// Step S11d (docs/hair.md, "Colliders"): the scene's colliders as the passes read them. The collider pass (hairColliders.hlsl)
// writes each one's HairColliderStateGPU this frame; an instance names its own in Hair.ColliderLists. Include after
// hairCommon.hlsli.

#include "Hair/HairRodShared.h"

// Step S11a: whether a transform differs at all from its previous one (bitwise, row by row).
bool HairTransformMoved(float4x4 transform, float4x4 previousTransform)
{
    return any(transform[0] != previousTransform[0]) || any(transform[1] != previousTransform[1]) || any(transform[2] != previousTransform[2]) ||
        any(transform[3] != previousTransform[3]);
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

HairRodPose HairColliderStartPose(HairColliderStateGPU state)
{
    HairRodPose pose;
    pose.rotation = HairQuatMake(state.startRotation.xyz, state.startRotation.w);
    pose.translation = state.startTranslation;
    pose.scale = state.startScale;
    return pose;
}

HairRodPose HairColliderEndPose(HairColliderStateGPU state)
{
    HairRodPose pose;
    pose.rotation = HairQuatMake(state.endRotation.xyz, state.endRotation.w);
    pose.translation = state.endTranslation;
    pose.scale = state.endScale;
    return pose;
}

// Whether a list entry's collider takes part in contacts: a capsule, or a solid field that holds its cells.
bool HairColliderSolid(HairColliderStateGPU state)
{
    return (state.flags & HAIR_COLLIDER_STATE_READY) != 0u;
}

// Step S11e (docs/hair.md, "Covering hair (helmets, hats)"): an instance's cover region, in its covering collider's mesh space
// (HairInstanceGPU::cover*). Above the rim (and under the top) along the cover's axis.
bool HairCoverAbove(HairInstanceGPU instance, float3 local)
{
    const float height = dot(local - instance.coverCenter, instance.coverAxis);
    return height > instance.coverRim && height < instance.coverTop;
}

// Within the cavity's ellipsoid grown by `grow`.
bool HairCoverWithin(HairInstanceGPU instance, float3 local, float grow)
{
    const float3 q = (local - instance.coverCenter) / max(instance.coverRadii + grow, 1.0e-6f);
    return dot(q, q) < 1.0f;
}

// Whether a point is captured by the cover (and squashed): above the rim within the capture reach, or in the band under the rim as deep
// as the shell is thick and within its outer surface (hair the shell's lip lands on).
bool HairCoverCaptures(HairInstanceGPU instance, float3 local)
{
    const float height = dot(local - instance.coverCenter, instance.coverAxis);
    return height < instance.coverTop && ((height > instance.coverRim && HairCoverWithin(instance, local, instance.coverReach)) ||
        (height > instance.coverRim - instance.coverShell && HairCoverWithin(instance, local, instance.coverShell)));
}

// A point moved into the cavity less the margin along its ray from the centre (a point inside stays). Every point on one ray goes to the
// same place, so a blend toward it may take its remaining share in each frame from wherever the point is.
float3 HairCoverSquash(HairInstanceGPU instance, float3 local)
{
    const float3 offset = local - instance.coverCenter;
    const float r = length(offset / max(instance.coverRadii - instance.coverMargin, 1.0e-4f));
    return r > 1.0f ? instance.coverCenter + offset / r : local;
}

// Step S12c: a point under the cover: above the rim, within the cavity grown by twice the shell's thickness and the margin (in the
// cavity, in the shell, or just outside it).
bool HairCoverUnder(HairInstanceGPU instance, float3 local)
{
    return dot(local - instance.coverCenter, instance.coverAxis) > instance.coverRim && HairCoverWithin(instance, local, 2.0f * instance.coverShell + instance.coverMargin);
}

// Step S12c: a point under the cover the shell overlaps or that lies just outside it: on the wrong side of the shell for hair under
// it. A cover's run takes such points after it (HairCoverRunTakes), so no pinned point squashed into the cavity neighbours a free one
// in or beyond the shell (a segment through it: a band cover on a tight shell held such guides at 5% strain and 128 parts a frame).
// With reach 1 m (a whole cover) every such point is captured anyway.
bool HairCoverOnShell(HairInstanceGPU instance, float3 local)
{
    return HairCoverUnder(instance, local) && !HairCoverWithin(instance, local, 0.0f);
}

// Step S12c: whether a cover's run takes a point: one it captures, or one on the shell (HairCoverOnShell: a band's crown hair the shell
// overlaps, which a guide of long segments can have without a point in the band). A run is the first point this takes, the points
// after it this takes, and all the points before it back toward the root while they are under
// the cover (HairCoverUnder): a hat band's run takes the crown hair between the root and the band with it. Left free, that section
// lay between two kinematic ends (the root and the band's pins) that the equip, a tight shell or the release moved apart: a band
// cover's release on the tight helmet held its guides at 0.7-1.1% strain and 128 parts a frame for 0.3 s.
bool HairCoverRunTakes(HairInstanceGPU instance, float3 local)
{
    return HairCoverCaptures(instance, local) || HairCoverOnShell(instance, local);
}

// The share of what is left of the blend this frame takes (coverFrom to coverTo of the way).
float HairCoverStepShare(HairInstanceGPU instance)
{
    return instance.coverFrom >= 1.0f ? 1.0f : saturate((instance.coverTo - instance.coverFrom) / (1.0f - instance.coverFrom));
}

#endif // HAIR_COLLIDERS_HLSLI
