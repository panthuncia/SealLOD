#ifndef HAIR_DRAG_HLSLI
#define HAIR_DRAG_HLSLI

// Stage 4 M0 (docs/hair.md, "Physical drag and media (M0)"): physical drag on the guides' points and the air they move
// through, for the simulate pass (hairSimulate.hlsl, step 2r). The arithmetic the CPU's tests share is Hair/HairDragShared.h;
// HairDragRelaxedStep is HairRodCpu.h's of the same name. The air's velocity is the ProceduralWind plugin's field where that
// plugin is in the graph and blowing (read through the renderer's consumer-neutral view, include/dynamicWindShared.hlsli,
// and the frame state it publishes by name: the hair plugin does not link it), and hair.sim's wind otherwise.

#include "include/dynamicWindShared.hlsli"
#include "Hair/HairDragShared.h"

// A point's move over a substep of h seconds from its last move `step`, the air's velocity `air`, the strand's direction
// `tangent` there and the acceleration `acceleration` (gravity less buoyancy): the velocity relative to the air, across and
// along the strand, relaxes exactly toward its terminal value at the drag rates of its speeds at the substep's start; the
// added mass divides what acts across. The result includes the acceleration's part of the move. `rateAcross`: the drag rate
// across at the substep's start speed (1/s, without the added mass; stage 4 M1's HairDragSolveWeight takes it). `exposure`
// (step S10a): the share of the fibres' isolated drag the point's lock takes (its rates only; 1: the fibre's own).
float3 HairDragRelaxedStep(float3 step, float3 air, float3 tangent, float3 acceleration, HairInstanceGPU instance, float h, float exposure, out float rateAcross)
{
    const float3 relative = step / h - air;
    const float along = dot(relative, tangent);
    const float3 across = relative - tangent * along;
    const float accelerationAlong = dot(acceleration, tangent);
    const float3 accelerationAcross = acceleration - tangent * accelerationAlong;
    const float inertia = 1.0f / (1.0f + instance.dragAddedMass);
    rateAcross = HairDragRateAcross(length(across), instance.dragViscousRate * exposure, instance.dragReynoldsPerSpeed);
    const float rateAcrossInertial = rateAcross * inertia;
    const float rateAlong = HairDragRateAlong(abs(along), instance.dragViscousRate * exposure, instance.dragReynoldsPerSpeed);
    const float3 newAcross = across * HairDragRelaxFactor(rateAcrossInertial, h) + accelerationAcross * (inertia * HairDragDriveFactor(rateAcrossInertial, h));
    const float newAlong = along * HairDragRelaxFactor(rateAlong, h) + accelerationAlong * HairDragDriveFactor(rateAlong, h);
    return (air + newAcross + tangent * newAlong) * h;
}

// Stage 4 M3 (docs/hair.md, "Anisotropic porous coupling (M3)"): the same among fibres whose array factors (HairDragArrayAcross /
// Along of the volume fraction about the point) are `arrayAcross` and `arrayAlong`: the porous coupling's per-fibre drag, whose
// volume mean is the tensor the local air field's exchange takes from the air.
float3 HairDragRelaxedStepIn(float3 step, float3 air, float3 tangent, float3 acceleration, HairInstanceGPU instance, float h,
    float arrayAcross, float arrayAlong, float exposure, out float rateAcross)
{
    const float3 relative = step / h - air;
    const float along = dot(relative, tangent);
    const float3 across = relative - tangent * along;
    const float accelerationAlong = dot(acceleration, tangent);
    const float3 accelerationAcross = acceleration - tangent * accelerationAlong;
    const float inertia = 1.0f / (1.0f + instance.dragAddedMass);
    rateAcross = HairDragRateAcrossIn(length(across), instance.dragViscousRate * exposure, instance.dragReynoldsPerSpeed, arrayAcross);
    const float rateAcrossInertial = rateAcross * inertia;
    const float rateAlong = HairDragRateAlongIn(abs(along), instance.dragViscousRate * exposure, instance.dragReynoldsPerSpeed, arrayAlong);
    const float3 newAcross = across * HairDragRelaxFactor(rateAcrossInertial, h) + accelerationAcross * (inertia * HairDragDriveFactor(rateAcrossInertial, h));
    const float newAlong = along * HairDragRelaxFactor(rateAlong, h) + accelerationAlong * HairDragDriveFactor(rateAlong, h);
    return (air + newAcross + tangent * newAlong) * h;
}

// The air's velocity at a point: hair.sim's wind, its speed varying along and across its direction and in time.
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

// Where a guide's air comes from this frame: the ProceduralWind field (its frame state, read once a guide) or hair.sim's wind.
struct HairAirSource
{
    bool procedural;
    DynamicWindFrameGPU frame;
    float gustPhase; // the instance's gust phase, as a foliage instance's (DynamicWindGust)
};

// frameIndex: the descriptor of Builtin::DynamicWind::FrameState, HAIR_INVALID_INDEX when the plugin is not in the graph.
HairAirSource HairMakeAirSource(HairSimFrameGPU sim, uint frameIndex, uint instanceIndex)
{
    HairAirSource source = (HairAirSource)0;
    source.procedural = false;
    if (sim.windSource == HAIR_WIND_SOURCE_PROCEDURAL && frameIndex != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<DynamicWindFrameGPU> frames = ResourceDescriptorHeap[frameIndex];
        source.frame = frames[0];
        // Blowing: the plugin's runtime strength above 0 (foliage does not move at 0 either).
        source.procedural = source.frame.strength > 0.0f;
    }
    source.gustPhase = DynamicWindPhase(instanceIndex ^ 0x68bc21ebu);
    return source;
}

// The air's velocity at a point, at `time` on hair's clock (hair.sim's wind) and `frameShare` of the way through the
// frame (the field's clock: its previous frame's time to this one's).
float3 HairAirVelocity(HairSimFrameGPU sim, HairAirSource source, float3 position, float time, float frameShare)
{
    if (source.procedural)
    {
        const float windTime = lerp(source.frame.previousTime, source.frame.currentTime, frameShare);
        return DynamicWindSampleRenderer(position, source.frame) * (source.frame.strength * sim.proceduralWindSpeed) *
            DynamicWindGust(windTime, source.frame.gustStrength, source.gustPhase);
    }
    return HairWind(sim, position, time);
}

#endif
