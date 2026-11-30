// The collective grid's shader side (step S5; docs/hair.md, "Collective grid (S5)"): what a guide point adds to the
// cells around it, as the grid pass splats it (hairGrid.hlsl) and the simulate pass works out again to leave a guide's
// own share out of what it gathers (hairSimulate.hlsl). The arithmetic the CPU's tests share is Hair/HairGridShared.h.
// Both sides take the same rows through the same functions, so a guide's own amounts are the integers it splatted.

#include "Hair/HairGridShared.h"

// Where a point is among the cells: its lower corner cell and its trilinear fractions.
struct HairGridPlace
{
    int3 base;
    float3 fraction;
};

HairGridPlace HairGridPlaceOf(float3 position, float3 origin, float voxel)
{
    precise const float3 g = float3(HairGridCellSpace(position.x, origin.x, voxel), HairGridCellSpace(position.y, origin.y, voxel),
        HairGridCellSpace(position.z, origin.z, voxel));
    HairGridPlace place;
    const float3 lower = floor(g);
    place.base = (int3)lower;
    place.fraction = g - lower;
    return place;
}

// A guide point's velocity as the grid takes it (m/s, clamped to HAIR_GRID_VELOCITY_LIMIT): the solver's
// (position - solverPrevious) over the guide's last substep (`substepSeconds`, its point 2's solverSeconds: the kinematic
// points 0 and 1 moved with the root over the same substep; an evaluated guide's is its motion over the frame), less
// `reference`, one velocity for the whole instance (its entity's): the same for every point, so it changes no difference
// and only keeps the numbers small. The PIC exchange acts on differences only: a group moving as one is not damped.
float3 HairGridPointVelocity(HairGuidePoint state, float substepSeconds, float3 reference)
{
    if (!(substepSeconds > 0.0f))
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    precise float3 velocity = (state.position - state.solverPrevious) / substepSeconds - reference;
    const float speed = length(velocity);
    return speed > HAIR_GRID_VELOCITY_LIMIT ? velocity * (HAIR_GRID_VELOCITY_LIMIT / speed) : velocity;
}

// The instance's reference velocity: its entity's translation over the frame (the grid pass and the simulate pass take it
// from the same transforms in the same frame).
float3 HairGridReferenceVelocity(float4x4 model, float4x4 previousModel, float frameSeconds)
{
    return frameSeconds > 0.0f ? (model[3].xyz - previousModel[3].xyz) / frameSeconds : float3(0.0f, 0.0f, 0.0f);
}

// What a point adds to the corner `corner` of its place: mass (x) and momentum (yzw), in the grid's units.
int4 HairGridCornerAmounts(HairGridPlace place, uint corner, float massUnits, float3 velocity)
{
    precise const float weight = HairVolumeCornerWeight(place.fraction.x, place.fraction.y, place.fraction.z, corner);
    return int4(HairGridMassAmount(weight, massUnits), HairGridMomentumAmount(weight, massUnits, velocity.x),
        HairGridMomentumAmount(weight, massUnits, velocity.y), HairGridMomentumAmount(weight, massUnits, velocity.z));
}

// A grid's origin: its cube about the groom's centre (in world space, through the entity's transform), on whole voxels.
float3 HairGridOrigin(float3 centre, float voxel, uint resolution)
{
    return (floor(centre / voxel) - (float)(resolution / 2u)) * voxel;
}
