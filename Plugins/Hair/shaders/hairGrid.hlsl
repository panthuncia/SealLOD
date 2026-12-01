// The collective grid (step S5; docs/hair.md, "Collective grid (S5)"): before the simulate pass, every guide of every
// simulated instance that has a grid this frame splats its points into it from the rows the frame before left (simulated
// and evaluated guides alike), and the simulate pass gathers from it (hairSimulate.hlsl) before its substeps. It runs only
// in frames that take a step (HairRuntime.cpp). Three dispatches with a barrier between them:
//   HairGridClearCS   - one thread group per HAIR_GRID_GROUP_CELLS cells of an instance (the frame's grid rows of
//                       Hair.SimGroups): the cells to 0;
//   HairGridSplatCS   - one thread per guide (the guide levels' rows: every guide, simulated or evaluated): each point's
//                       mass (the fibre length it stands for, Hair.GuideRestPoints' w, times gridMassScale), momentum
//                       (HairGridPointVelocity) and fibre volume into the 8 cells about it, trilinear, by atomic adds;
//                       the instance's first guide writes its HairGridStateGPU;
//   HairGridMeasureCS - the cell groups again: the grid's metrics (HAIR_SIM_METRIC_GRID_*), and in the first frame after the
//                       instance was reset (its guides on their rest pose, HAIR_SIM_FLAG_GRID_REST) the largest cell mass,
//                       which the pressure's threshold is a multiple of;
//   HairGridAirCS     - stage 4 M1, with the physical drag and shielding (HairSimFrameGPU::airShieldScale above 0): the cell
//                       groups again, after the splat; each cell's transmittance, marched upstream through the fibres and the
//                       body's colliders (docs/hair.md, "Volumetric wind and shielding (M1)").
// Stage 4 M2's local air field steps after these, in its own passes (hairAir.hlsl); the clear leaves its channels alone.

#include "HairShaders/hairCommon.hlsli"

// HairGridPass::Record. The entities' rows are bound by name.
#define HAIR_INSTANCES UintRootConstant0            // StructuredBuffer<HairInstanceGPU>
#define HAIR_GUIDE_POINT_RANGES UintRootConstant1   // StructuredBuffer<HairGuidePointRange>
#define HAIR_GUIDE_POINTS UintRootConstant2         // StructuredBuffer<HairGuidePoint>
#define HAIR_GUIDE_REST_POINTS UintRootConstant3    // StructuredBuffer<float4>: the guides' rest points, w the fibre they stand for
#define HAIR_SIM_GRID UintRootConstant4             // RWStructuredBuffer<uint>: the cells, HAIR_GRID_CHANNELS int32 each
#define HAIR_GRID_STATE UintRootConstant5           // RWStructuredBuffer<HairGridStateGPU>, per instance row
#define HAIR_SIM_FRAME UintRootConstant6            // StructuredBuffer<HairSimFrameGPU>
#define HAIR_SIM_METRICS UintRootConstant7          // RWStructuredBuffer<uint>
#define HAIR_SIM_GROUPS UintRootConstant8           // StructuredBuffer<HairSimGroup>
#define HAIR_SIM_GROUP_FIRST UintRootConstant9      // the dispatch's first row of HAIR_SIM_GROUPS
#define HAIR_SIM_PREVIOUS UintRootConstant10        // StructuredBuffer<HairSimPreviousRow>: HairSimPreviousModel's rows
// Stage 4 M1's air pass (HairGridAirCS):
#define HAIR_GRID_AIR UintRootConstant11            // RWStructuredBuffer<float>: a cell's transmittance (Hair.GridAir)
#define HAIR_COLLIDERS UintRootConstant12           // StructuredBuffer<HairColliderGPU>
#define HAIR_MESH_COLLIDERS UintRootConstant13      // StructuredBuffer<HairMeshColliderGPU>
#define HAIR_MESH_FIELDS UintRootConstant14         // StructuredBuffer<uint2>: the mesh colliders' fields
#define HAIR_WIND_FRAME UintRootConstant15          // StructuredBuffer<DynamicWindFrameGPU>; HAIR_INVALID_INDEX: not in the graph
// Stage 4 M3's orientation splat (HairGridSplatCS):
#define HAIR_GUIDE_ROD_REST UintRootConstant18      // StructuredBuffer<HairGuideRodRest>: `mass` holds the row's fibre alignment on the GPU

#include "HairShaders/hairRootFrame.hlsli"
#include "HairShaders/hairGrid.hlsli"
#include "HairShaders/hairMeshField.hlsli"
#include "HairShaders/hairDrag.hlsli"
#include "HairShaders/hairAir.hlsli"

[shader("compute")]
[numthreads(64, 1, 1)]
void HairGridClearCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    const HairSimGroup group = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    const HairInstanceGPU instance = instances[group.instanceIndex];
    for (uint cell = groupIndex; cell < group.count; cell += 64u)
    {
        const uint row = (instance.gridCellBase + group.firstRank + cell) * HAIR_GRID_CHANNELS;
        for (uint channel = 0u; channel < HAIR_GRID_CLEARED_CHANNELS; ++channel) // not the fluid's (stage 4 M2)
        {
            grid[row + channel] = 0u;
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairGridSplatCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    const HairSimGroup simGroup = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    const uint instanceIndex = simGroup.instanceIndex;
    const HairInstanceGPU instance = instances[instanceIndex];
    const uint rank = simGroup.firstRank + groupIndex;
    if ((instance.simFlags & HAIR_SIM_FLAG_ENABLED) == 0u || instance.guidePointBase == HAIR_INVALID_INDEX ||
        instance.gridResolution == 0u || groupIndex >= simGroup.count || rank >= instance.guideCount)
    {
        return;
    }
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
    RWStructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
    const HairSimFrameGPU sim = simFrame[0];
    // The grid's place this frame: the simulate pass's transform of the entity, the groom's centre through it.
    const PerObjectBuffer object = HairSimPreviousModel(perObject[instance.perObjectIndex], simPrevious[instanceIndex]);
    const float3 reference = HairGridReferenceVelocity(object.model, object.prevModel, sim.gridFrameSeconds);
    const float3 origin = HairGridOrigin(mul(float4(instance.gridCentre, 1.0f), object.model).xyz, instance.gridVoxel, instance.gridResolution);
    if (rank == 0u)
    {
        gridStates[instanceIndex].origin = origin;
        gridStates[instanceIndex].frameSeconds = sim.gridFrameSeconds;
        gridStates[instanceIndex].frame = sim.frameNumber;
        gridStates[instanceIndex].cellBase = instance.gridCellBase;
        gridStates[instanceIndex].resolution = instance.gridResolution;
        if ((instance.simFlags & HAIR_SIM_FLAG_GRID_REST) != 0u)
        {
            gridStates[instanceIndex].restMassMax = 0u; // the measure pass takes this frame's
        }
        // Stage 4 M2: the measure pass takes this frame's fastest hair; the air field's step reads whether its last left it quiet.
        gridStates[instanceIndex].hairSpeedMax = 0u;
        gridStates[instanceIndex].airQuiet = (float)gridStates[instanceIndex].airDisturbanceMax * 1.0e-3f < sim.airSleepSpeed ? 1u : 0u;
    }

    StructuredBuffer<HairGuidePointRange> guidePointRanges = ResourceDescriptorHeap[HAIR_GUIDE_POINT_RANGES];
    StructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS];
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS];
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    const HairGuidePointRange range = guidePointRanges[instance.guideBase + rank];
    const uint base = instance.guidePointBase + range.offset;
    const uint restBase = instance.guideRestBase + range.offset;
    // Only rows the simulate or guide-level pass wrote in the frame before (an instance that starts this frame has none).
    if ((instance.simFlags & HAIR_SIM_FLAG_RESET) != 0u || range.count < 3u ||
        guidePoints[base + 1u].guideState != HAIR_GUIDE_STAMP(instanceIndex, sim.frameNumber - 1u))
    {
        return;
    }
    const float substepSeconds = guidePoints[base + 2u].solverSeconds;
    // Stage 4 M3: an instance with a local air field and the porous coupling also splats its orientation tensor, sum V t t^T
    // over its fibres (HairAirFibreTensor: each guide point's direction toward it from the point before, point 0's toward point
    // 1, with the row's fibre alignment), in fibre volume units like channel HAIR_GRID_FIBRE_VOLUME.
    const bool orientation = (sim.airFlags & HAIR_SIM_AIR_POROUS) != 0u && (instance.airFieldFlags & HAIR_AIR_FIELD_LIVE) != 0u;
    float3 before = guidePoints[base].position;
    for (uint pointIndex = 0u; pointIndex < range.count; ++pointIndex)
    {
        const HairGuidePoint state = guidePoints[base + pointIndex];
        const float massUnits = guideRest[restBase + pointIndex].w * instance.gridMassScale;
        const HairGridPlace place = HairGridPlaceOf(state.position, origin, instance.gridVoxel);
        const float3 velocity = HairGridPointVelocity(state, substepSeconds, reference);
        HairSym3 fibres = HairSym3Make(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        if (orientation)
        {
            StructuredBuffer<HairGuideRodRest> rodRests = ResourceDescriptorHeap[HAIR_GUIDE_ROD_REST];
            const float3 t = HairSafeNormalize(pointIndex == 0u ? guidePoints[base + 1u].position - state.position : state.position - before,
                float3(0.0f, -1.0f, 0.0f));
            const float packed = rodRests[restBase + pointIndex].mass;
            const float alignment = HairRodRestAlignment(packed);
            fibres = HairAirFibreTensor(t.x, t.y, t.z, alignment > 0.0f ? alignment : 1.0f);
            // Step S10a: weighted by the guide's exposure (the exchange takes the cell's mean as the trace over the fibre volume).
            if ((sim.airFlags & HAIR_SIM_AIR_GUIDE_EXPOSURE) != 0u)
            {
                const float exposure = HairRodRestExposure(packed);
                fibres = HairSym3Make(fibres.xx * exposure, fibres.yy * exposure, fibres.zz * exposure, fibres.xy * exposure, fibres.xz * exposure,
                    fibres.yz * exposure);
            }
        }
        before = state.position;
        for (uint corner = 0u; corner < 8u; ++corner)
        {
            const uint cell = HairGridCornerCell(place.base.x, place.base.y, place.base.z, corner, instance.gridResolution);
            if (cell == HAIR_INVALID_INDEX)
            {
                continue;
            }
            const int4 amounts = HairGridCornerAmounts(place, corner, massUnits, velocity);
            if (amounts.x == 0 && all(amounts.yzw == 0))
            {
                continue;
            }
            const uint row = (instance.gridCellBase + cell) * HAIR_GRID_CHANNELS;
            InterlockedAdd(grid[row + HAIR_GRID_MASS], asuint(amounts.x));
            InterlockedAdd(grid[row + HAIR_GRID_MOMENTUM], asuint(amounts.y));
            InterlockedAdd(grid[row + HAIR_GRID_MOMENTUM + 1u], asuint(amounts.z));
            InterlockedAdd(grid[row + HAIR_GRID_MOMENTUM + 2u], asuint(amounts.w));
            // Fibre volume in units of a mass unit over the fibre's density: the mass's own number for one material, kept
            // as its own channel for what changes a point's mass and not its volume (stage 4's wet hair).
            InterlockedAdd(grid[row + HAIR_GRID_FIBRE_VOLUME], asuint(amounts.x));
            if (orientation)
            {
                precise const float units = HairVolumeCornerWeight(place.fraction.x, place.fraction.y, place.fraction.z, corner) * massUnits;
                InterlockedAdd(grid[row + HAIR_GRID_ORIENTATION], asuint(HairGridQuantize(units * fibres.xx)));
                InterlockedAdd(grid[row + HAIR_GRID_ORIENTATION + 1u], asuint(HairGridQuantize(units * fibres.yy)));
                InterlockedAdd(grid[row + HAIR_GRID_ORIENTATION + 2u], asuint(HairGridQuantize(units * fibres.zz)));
                InterlockedAdd(grid[row + HAIR_GRID_ORIENTATION + 3u], asuint(HairGridQuantize(units * fibres.xy)));
                InterlockedAdd(grid[row + HAIR_GRID_ORIENTATION + 4u], asuint(HairGridQuantize(units * fibres.xz)));
                InterlockedAdd(grid[row + HAIR_GRID_ORIENTATION + 5u], asuint(HairGridQuantize(units * fibres.yz)));
            }
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairGridMeasureCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    RWStructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
    RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
    const HairSimGroup group = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    const uint instanceIndex = group.instanceIndex;
    const HairInstanceGPU instance = instances[instanceIndex];
    const HairSimFrameGPU sim = simFrame[0];
    const bool reset = (instance.simFlags & HAIR_SIM_FLAG_GRID_REST) != 0u;
    const float threshold = sim.gridThreshold * (float)gridStates[instanceIndex].restMassMax;
    // Stage 4 M2: the fastest hair in the grid (the world's velocity), for the air field's sleep.
    const bool airField = (instance.airFieldFlags & HAIR_AIR_FIELD_LIVE) != 0u;
    float3 reference = float3(0.0f, 0.0f, 0.0f);
    if (airField)
    {
        StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
        StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
        const PerObjectBuffer object = HairSimPreviousModel(perObject[instance.perObjectIndex], simPrevious[instanceIndex]);
        reference = HairGridReferenceVelocity(object.model, object.prevModel, sim.gridFrameSeconds);
    }
    uint occupied = 0u;
    uint dense = 0u;
    uint largest = 0u;
    uint total = 0u;
    uint fastest = 0u;
    for (uint cell = groupIndex; cell < group.count; cell += 64u)
    {
        const uint row = (instance.gridCellBase + group.firstRank + cell) * HAIR_GRID_CHANNELS;
        const int mass = asint(grid[row + HAIR_GRID_MASS]);
        const uint units = (uint)max(mass, 0);
        occupied += units >= HAIR_GRID_OCCUPIED_UNITS ? 1u : 0u;
        dense += !reset && HairGridOverpressure(mass, threshold) > 0.0f ? 1u : 0u;
        largest = max(largest, units);
        total += units;
        if (airField && mass > 0)
        {
            const float3 momentum = float3((float)asint(grid[row + HAIR_GRID_MOMENTUM]), (float)asint(grid[row + HAIR_GRID_MOMENTUM + 1u]),
                (float)asint(grid[row + HAIR_GRID_MOMENTUM + 2u]));
            fastest = max(fastest, (uint)min(length(momentum * (HAIR_GRID_VELOCITY_UNIT / (float)mass) + reference) * 1000.0f, 4.0e9f));
        }
    }
    occupied = WaveActiveSum(occupied);
    dense = WaveActiveSum(dense);
    largest = WaveActiveMax(largest);
    total = WaveActiveSum(total);
    fastest = WaveActiveMax(fastest);
    if (WaveIsFirstLane())
    {
        const uint row = instanceIndex * HAIR_SIM_METRIC_COUNT;
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_GRID_CELLS], occupied);
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_GRID_DENSE_CELLS], dense);
        InterlockedMax(metrics[row + HAIR_SIM_METRIC_GRID_MASS_MAX], largest);
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_GRID_MASS_SUM], total);
        if (reset)
        {
            InterlockedMax(gridStates[instanceIndex].restMassMax, largest);
        }
        if (airField)
        {
            InterlockedMax(gridStates[instanceIndex].hairSpeedMax, fastest);
        }
        if (group.firstRank == 0u)
        {
            // (The rest maximum as the frame began: this frame's own when it was reset is written by the line above, read next frame.)
            InterlockedMax(metrics[row + HAIR_SIM_METRIC_GRID_REST_MASS_MAX], gridStates[instanceIndex].restMassMax);
        }
    }
}

// Stage 4 M1: the cell's transmittance, the share of the free air's velocity relative to the hair in it that its fibres feel.
// The relative flow is the air's velocity at the cell (hair.sim's wind or the ProceduralWind field, at the frame's end) less the
// hair's mean velocity there (the cell's momentum over its mass; the entity's velocity in an empty cell). The march goes
// upstream from the cell's upstream face a voxel a step, to the grid's edge, slowing the air by the momentum the fibres in each
// step take (HairAirAttenuated: the fibre length in the step's trilinear sample, the same drag law the fibres feel) and stopping
// it in the colliders (capsules at the frame's pose and the mesh collider's field; a step within half a voxel of a surface lets
// through the share outside it): that is the speed U_in entering the cell. The cell's own fibres then take it to U_out over a
// voxel, and the cell holds the speed at which its fibres, all at it, would take what the air lost crossing them
// (HairAirCellSpeed), over the free relative speed. Not the value at the centre: with hair a few millimetres deep stopping the
// air (2 cm cells), the centre's value is near 0 in every cell with hair in it and the guide points would take almost none of
// the momentum the layer takes from the air. 1 where nothing flows.
[shader("compute")]
[numthreads(64, 1, 1)]
void HairGridAirCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    RWStructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
    RWStructuredBuffer<float> gridAir = ResourceDescriptorHeap[HAIR_GRID_AIR];
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
    const HairSimGroup group = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x];
    const uint instanceIndex = group.instanceIndex;
    const HairInstanceGPU instance = instances[instanceIndex];
    const HairSimFrameGPU sim = simFrame[0];
    // (Stage 4 M2: an instance whose guides read only its air field has no use for the march.)
    if (instance.gridResolution == 0u || instance.airFieldWeight >= 1.0f)
    {
        return;
    }
    const uint resolution = instance.gridResolution;
    const float voxel = instance.gridVoxel;
    const float3 origin = gridStates[instanceIndex].origin;
    const PerObjectBuffer object = HairSimPreviousModel(perObject[instance.perObjectIndex], simPrevious[instanceIndex]);
    const float3 reference = HairGridReferenceVelocity(object.model, object.prevModel, sim.gridFrameSeconds);
    // The air's sink a fibre volume unit gives: L nu, L the fibre length a cubic metre holds (a unit is 1 / gridMassScale metres
    // of fibre in groom space, times the entity's scale), with the artist's scale.
    // Step S10a: times the instance's drag exposure (its groom's mean with per-guide exposure).
    const float sinkPerUnit = sim.airShieldScale * sim.airKinematicViscosity * HairModelScale(object.model) * instance.dragExposure /
        max(instance.gridMassScale * voxel * voxel * voxel, 1.0e-30f);

    // The colliders at this frame's pose: the capsules on the head (the attach bone's, else the entity's) and the body, and the
    // mesh collider's field in its entity's mesh space.
    float4x4 headTransform = object.model;
    if (instance.skinningInstanceSlot != HAIR_INVALID_INDEX && instance.attachBone != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<SkinningInstanceGPUInfo> infos = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
        StructuredBuffer<HairRootSkinMatrix> bones = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
        const SkinningInstanceGPUInfo info = infos[instance.skinningInstanceSlot];
        if (instance.attachBone < info.boneCount)
        {
            headTransform = mul(bones[info.transformOffsetMatrices + instance.attachBone], object.model);
        }
    }
    const float4x4 bodyTransform = instance.bodyObjectIndex != HAIR_INVALID_INDEX ? perObject[instance.bodyObjectIndex].model : headTransform;
    StructuredBuffer<HairColliderGPU> colliders = ResourceDescriptorHeap[HAIR_COLLIDERS];
    const uint capsuleCount = min(instance.colliderCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    float3 capsuleA[HAIR_MAX_COLLIDERS_PER_INSTANCE];
    float3 capsuleB[HAIR_MAX_COLLIDERS_PER_INSTANCE];
    float capsuleRadius[HAIR_MAX_COLLIDERS_PER_INSTANCE];
    for (uint c = 0u; c < HAIR_MAX_COLLIDERS_PER_INSTANCE; ++c)
    {
        capsuleA[c] = float3(0.0f, 0.0f, 0.0f);
        capsuleB[c] = capsuleA[c];
        capsuleRadius[c] = 0.0f;
        if (c < capsuleCount)
        {
            const HairColliderGPU collider = colliders[instance.colliderBase + c];
            const float4x4 transform = collider.frame == HAIR_COLLIDER_FRAME_BODY ? bodyTransform : headTransform;
            capsuleA[c] = mul(float4(collider.a, 1.0f), transform).xyz;
            capsuleB[c] = mul(float4(collider.b, 1.0f), transform).xyz;
            capsuleRadius[c] = collider.radius * HairModelScale(transform);
        }
    }
    StructuredBuffer<HairMeshColliderGPU> meshColliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
    HairMeshColliderGPU field = (HairMeshColliderGPU)0;
    bool hasField = false;
    float4x4 fieldTransform = object.model;
    if (instance.meshColliderRow != HAIR_INVALID_INDEX)
    {
        field = meshColliders[instance.meshColliderRow];
        hasField = (field.flags & (HAIR_MESH_COLLIDER_FLAG_READY | HAIR_MESH_COLLIDER_FLAG_MEASURE_ONLY)) == HAIR_MESH_COLLIDER_FLAG_READY;
        fieldTransform = perObject[field.objectIndex].model;
    }
    const float fieldScale = HairModelScale(fieldTransform);

    const HairAirSource source = HairMakeAirSource(sim, HAIR_WIND_FRAME, instanceIndex);
    const float time = sim.time + sim.stepSeconds * (float)sim.stepCount;
    const uint steps = (uint)ceil(1.7321f * (float)resolution) + 1u;
    float lost = 0.0f; // N: the momentum the air loses crossing this thread's cells (a measure)
    for (uint local = groupIndex; local < group.count; local += 64u)
    {
        const uint cell = group.firstRank + local;
        const uint x = cell % resolution;
        const uint y = (cell / resolution) % resolution;
        const uint z = cell / (resolution * resolution);
        const float3 centre = origin + (float3((float)x, (float)y, (float)z) + 0.5f) * voxel;
        const uint row = (instance.gridCellBase + cell) * HAIR_GRID_CHANNELS;
        const int mass = asint(grid[row + HAIR_GRID_MASS]);
        const float3 hairVelocity = mass > 0
            ? float3((float)asint(grid[row + HAIR_GRID_MOMENTUM]), (float)asint(grid[row + HAIR_GRID_MOMENTUM + 1u]),
                (float)asint(grid[row + HAIR_GRID_MOMENTUM + 2u])) * (HAIR_GRID_VELOCITY_UNIT / (float)mass) + reference
            : reference;
        const float3 relative = HairAirVelocity(sim, source, centre, time, 1.0f) - hairVelocity;
        const float speed = length(relative);
        float transmittance = 1.0f;
        if (speed > 1.0e-4f)
        {
            const float3 upstream = -relative / speed;
            float air = speed;
            for (uint k = 0u; k < steps && air > 1.0e-4f * speed; ++k)
            {
                const float3 p = centre + upstream * (((float)k + 1.0f) * voxel);
                const float3 g = (p - origin) / voxel;
                if (any(g < 0.0f) || any(g > (float)resolution))
                {
                    break;
                }
                // The colliders: the nearest surface's signed distance.
                float gap = HAIR_MESH_FAR;
                for (uint c2 = 0u; c2 < capsuleCount; ++c2)
                {
                    float3 nearest;
                    float parameter;
                    gap = min(gap, HairCapsuleDistance(p, capsuleA[c2], capsuleB[c2], capsuleRadius[c2], nearest, parameter));
                }
                if (hasField)
                {
                    float3 gradient;
                    uint nearestCell;
                    const float3 meshPoint = mul((float3x3)fieldTransform, p - fieldTransform[3].xyz) / max(fieldScale * fieldScale, 1.0e-12f);
                    const float d = HairMeshFieldDistance(field, meshPoint, 1.0f, gradient, nearestCell);
                    gap = d >= HAIR_MESH_FAR ? gap : min(gap, d * fieldScale);
                }
                air *= saturate(gap / voxel + 0.5f);
                // The fibres in the step (trilinear).
                const HairGridPlace place = HairGridPlaceOf(p, origin, voxel);
                float units = 0.0f;
                for (uint corner = 0u; corner < 8u; ++corner)
                {
                    const uint sampleCell = HairGridCornerCell(place.base.x, place.base.y, place.base.z, corner, resolution);
                    if (sampleCell != HAIR_INVALID_INDEX)
                    {
                        units += HairVolumeCornerWeight(place.fraction.x, place.fraction.y, place.fraction.z, corner) *
                            (float)asint(grid[(instance.gridCellBase + sampleCell) * HAIR_GRID_CHANNELS + HAIR_GRID_FIBRE_VOLUME]);
                    }
                }
                air = HairAirAttenuated(air, units * sinkPerUnit, instance.dragReynoldsPerSpeed, voxel);
            }
            // The cell's own fibres, across it: the speed at which they take what the air loses (HairAirCellSpeed).
            const float ownSink = (float)max(asint(grid[row + HAIR_GRID_FIBRE_VOLUME]), 0) * sinkPerUnit;
            transmittance = air > 1.0e-4f * speed ? HairAirCellSpeed(air, ownSink, instance.dragReynoldsPerSpeed, voxel) / speed : 0.0f;
            const float leaving = air > 1.0e-4f * speed ? HairAirAttenuated(air, ownSink, instance.dragReynoldsPerSpeed, voxel) : 0.0f;
            lost += 0.5f * sim.airDensity * (air * air - leaving * leaving) * voxel * voxel;
        }
        gridAir[instance.gridCellBase + cell] = transmittance;
    }
    lost = WaveActiveSum(lost);
    if (WaveIsFirstLane())
    {
        RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
        InterlockedAdd(metrics[instanceIndex * HAIR_SIM_METRIC_COUNT + HAIR_SIM_METRIC_AIR_LOST], (uint)(lost / HAIR_SIM_METRIC_AIR_NEWTON_UNIT + 0.5f));
    }
}
