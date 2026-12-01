// The local air field (stage 4 M2; docs/hair.md, "Local airflow (M2)"): for the near tier's instances with the physical drag and
// hair.medium airflow, a persistent incompressible air velocity in the collective grid's cells (HairAirShared.h: a staggered
// grid in the fluid channels; the outermost layer the far field). The channels hold the disturbance u' of the free air U (hair.sim's
// wind or the ProceduralWind field): the air is U + u'. The free air is the far field's flow, which its own pressure drives,
// and the disturbance obeys the same equations, advected by the whole velocity; so wind reaches the inside of the grid at once
// and leaves it at once, with no history of the free air kept. Stepped once a frame (or less often) after the grid pass has
// splatted the hair, before the simulate pass, whose guides read it as their air (hairAir.hlsli). The passes, each over the
// frame's air cell groups (Hair.SimGroups rows of the instances with a field), with a barrier between them:
//   HairAirAdvectCS    - semi-Lagrangian advection of the disturbance, a second-order backtrace through the air as the last step
//                        left it (at the origin it was written at: the grid translates with the character, so this is also the
//                        shift by whole cells), into Hair.AirWork; the far field's faces hold none; a field that starts, none;
//   HairAirVorticityCS - the advected field's vorticity at each cell's centre, and whether the centre is in a body (the
//                        capsules at the frame's pose and the mesh collider's field);
//   HairAirForcesCS    - each solved face: in a body, the body's velocity there (no flow through it, at its own velocity);
//                        otherwise vorticity confinement and (stage 4 M3) the sponge next to the far field; into the fluid channels;
//   HairAirPressureCS  - one red-black Gauss-Seidel sweep with over-relaxation of the pressure (as phi = p dt / rho, so that
//                        u -= grad phi), on the solved cells of one colour; phi 0 in the far field, no flow through a body;
//   HairAirProjectCS   - u -= grad phi on every solved face (and a copy into Hair.AirWork);
//   HairAirExchangeCS  - the implicit, momentum-conserving exchange with the hair in the two cells either side of each solved
//                        face (HairAirExchangeShare), last, so that the guides read the air after it (docs/hair.md says why);
//   HairAirMeasureCS   - the divergence left, the energy and largest disturbance, the wake; the origin the field now has.
// An instance's passes all do nothing in a frame whose airFieldSeconds is 0, or while the field sleeps: its last step left it
// quiet, the hair in it is still (the grid's measure pass) and no free air blows (every pass decides alike from the same rows).

#include "HairShaders/hairCommon.hlsli"

// HairGridPass::Record (the grid pass's constants, then the air's).
#define HAIR_INSTANCES UintRootConstant0            // StructuredBuffer<HairInstanceGPU>
#define HAIR_SIM_GRID UintRootConstant4             // RWStructuredBuffer<uint>: the grid's cells, the fluid channels the field
#define HAIR_GRID_STATE UintRootConstant5           // RWStructuredBuffer<HairGridStateGPU>, per instance row
#define HAIR_SIM_FRAME UintRootConstant6            // StructuredBuffer<HairSimFrameGPU>
#define HAIR_SIM_METRICS UintRootConstant7          // RWStructuredBuffer<uint>
#define HAIR_SIM_GROUPS UintRootConstant8           // StructuredBuffer<HairSimGroup>
#define HAIR_SIM_GROUP_FIRST UintRootConstant9      // the dispatch's first row of HAIR_SIM_GROUPS
#define HAIR_SIM_PREVIOUS UintRootConstant10        // StructuredBuffer<HairSimPreviousRow>
#define HAIR_COLLIDERS UintRootConstant12           // StructuredBuffer<HairColliderGPU>
#define HAIR_MESH_COLLIDERS UintRootConstant13      // StructuredBuffer<HairMeshColliderGPU>
#define HAIR_MESH_FIELDS UintRootConstant14         // StructuredBuffer<uint2>
#define HAIR_WIND_FRAME UintRootConstant15          // StructuredBuffer<DynamicWindFrameGPU>; HAIR_INVALID_INDEX: not in the graph
#define HAIR_AIR_WORK UintRootConstant16            // RWStructuredBuffer<float4>: two a cell (Hair.AirWork)
#define HAIR_AIR_SWEEP UintRootConstant17           // the pressure pass's sweep: bit 0 its colour, the rest the sweep's number

#include "HairShaders/hairRootFrame.hlsli"
#include "HairShaders/hairGrid.hlsli"
#include "HairShaders/hairMeshField.hlsli"
#include "HairShaders/hairDrag.hlsli"
#include "HairShaders/hairAir.hlsli"

// Hair.AirWork's two rows a cell: the advected velocity on the cell's lower faces and phi; the vorticity at its centre and the
// signed distance from its centre to the nearest body (negative inside: the cell is solid).
#define HAIR_AIR_WORK_VELOCITY 0u
#define HAIR_AIR_WORK_VORTICITY 1u
// Stage 4 M3: the exchange's fixed-point passes for the rates at the relative velocity after it.
#define HAIR_AIR_EXCHANGE_PASSES 3u
// Stage 4 M3: the sponge's solved layers next to the far field (HairAirSpongeFactor).
#define HAIR_AIR_SPONGE_CELLS 3u

struct HairAirContext
{
    HairInstanceGPU instance;
    uint instanceIndex;
    HairSimFrameGPU sim;
    int n;
    float voxel;
    float3 origin;      // where the field is written this step
    float3 oldOrigin;   // where its last step wrote it
    float seconds;      // the step
    float3 reference;   // the instance's reference velocity (the grid's momentum is less it)
    bool reset;
    HairAirSource source;
    float time;
    float kilogramsPerUnit; // a grid mass unit, kg
    float fluidMass;        // a cell's air, kg
    float fractionPerUnit;  // stage 4 M3: the fibre volume fraction one fibre volume unit makes in a cell
    PerObjectBuffer object;
};

float3 HairAirFree(HairAirContext c, float3 position)
{
    return HairAirVelocity(c.sim, c.source, position, c.time, 1.0f);
}


// The air's context for a thread group; false when the instance's field does not step this frame.
bool HairAirLoad(uint groupId, out HairSimGroup group, out HairAirContext c)
{
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES];
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS];
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME];
    RWStructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
    group = simGroups[HAIR_SIM_GROUP_FIRST + groupId];
    c = (HairAirContext)0;
    c.instanceIndex = group.instanceIndex;
    c.instance = instances[c.instanceIndex];
    c.sim = simFrame[0];
    if ((c.instance.airFieldFlags & HAIR_AIR_FIELD_LIVE) == 0u || !(c.instance.airFieldSeconds > 0.0f) || c.instance.gridResolution < 3u)
    {
        return false;
    }
    const HairGridStateGPU state = gridStates[c.instanceIndex];
    c.n = (int)c.instance.gridResolution;
    c.voxel = c.instance.gridVoxel;
    c.origin = state.origin;
    c.oldOrigin = state.airOrigin;
    c.seconds = c.instance.airFieldSeconds;
    c.reset = (c.instance.airFieldFlags & HAIR_AIR_FIELD_RESET) != 0u;
    c.object = HairSimPreviousModel(perObject[c.instance.perObjectIndex], simPrevious[c.instanceIndex]);
    c.reference = HairGridReferenceVelocity(c.object.model, c.object.prevModel, c.sim.gridFrameSeconds);
    c.source = HairMakeAirSource(c.sim, HAIR_WIND_FRAME, c.instanceIndex);
    c.time = c.sim.time + c.sim.stepSeconds * (float)c.sim.stepCount;
    // A grid mass unit: 1 / gridMassScale metres of fibre (groom space) at the entity's scale, times the fibre's mass per length,
    // rho_f nu / viscousRate (mu / (mu / lambda)).
    c.kilogramsPerUnit = HairModelScale(c.object.model) * c.sim.airDensity * c.sim.airKinematicViscosity /
        max(c.instance.dragViscousRate * c.instance.gridMassScale, 1.0e-30f);
    c.fluidMass = c.sim.airDensity * c.voxel * c.voxel * c.voxel;
    // Stage 4 M3: a fibre volume unit is 1 / gridMassScale metres of fibre (groom space, times the entity's scale) of diameter
    // d = (rho_f d / mu) nu.
    const float diameter = c.instance.dragReynoldsPerSpeed * c.sim.airKinematicViscosity;
    c.fractionPerUnit = HairModelScale(c.object.model) * 0.78539816f * diameter * diameter /
        max(c.instance.gridMassScale * c.voxel * c.voxel * c.voxel, 1.0e-30f);
    // Asleep: the last step left the field quiet, the hair in it is still and no free air blows at the grid's centre.
    if (!c.reset && state.airQuiet != 0u && (float)state.hairSpeedMax * 1.0e-3f < c.sim.airSleepSpeed)
    {
        const float3 centre = c.origin + 0.5f * (float)c.n * c.voxel;
        if (length(HairAirFree(c, centre)) < c.sim.airSleepSpeed)
        {
            return false;
        }
    }
    return true;
}

uint HairAirFluidRow(HairAirContext c, uint cell, uint axis)
{
    return (c.instance.gridCellBase + cell) * HAIR_GRID_CHANNELS + HAIR_GRID_FLUID + axis;
}

uint HairAirWorkRow(HairAirContext c, uint cell, uint row)
{
    return (c.instance.gridCellBase + cell) * 2u + row;
}

// Where the lower face along `axis` of a cell is.
float3 HairAirFacePosition(HairAirContext c, int3 cell, uint axis)
{
    const float3 half = float3(axis == 0u ? 0.0f : 0.5f, axis == 1u ? 0.0f : 0.5f, axis == 2u ? 0.0f : 0.5f);
    return c.origin + ((float3)cell + half) * c.voxel;
}

int3 HairAirAxis(uint axis)
{
    return int3(axis == 0u ? 1 : 0, axis == 1u ? 1 : 0, axis == 2u ? 1 : 0);
}

// One component of the disturbance as the field's last step left it (the fluid channels at the old origin), at a point; none
// outside the cells.
float HairAirOldComponent(RWStructuredBuffer<uint> grid, HairAirContext c, uint axis, float3 position)
{
    int3 base;
    float3 fraction;
    if (!HairAirFacePlace(position, c.oldOrigin, c.voxel, axis, (uint)c.n, base, fraction))
    {
        return 0.0f;
    }
    float sum = 0.0f;
    for (uint corner = 0u; corner < 8u; ++corner)
    {
        const int3 at = base + int3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
        sum += HairVolumeCornerWeight(fraction.x, fraction.y, fraction.z, corner) * asfloat(grid[HairAirFluidRow(c, HairAirCellIndex(at, (uint)c.n), axis)]);
    }
    return sum;
}

float3 HairAirOldVelocity(RWStructuredBuffer<uint> grid, HairAirContext c, float3 position)
{
    return float3(HairAirOldComponent(grid, c, 0u, position), HairAirOldComponent(grid, c, 1u, position), HairAirOldComponent(grid, c, 2u, position));
}

// The advected (or projected) disturbance in Hair.AirWork (at the new origin) at a point; none outside the cells.
float3 HairAirWorkVelocity(RWStructuredBuffer<float4> work, HairAirContext c, float3 position)
{
    float3 velocity = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (uint axis = 0u; axis < 3u; ++axis)
    {
        int3 base;
        float3 fraction;
        if (!HairAirFacePlace(position, c.origin, c.voxel, axis, (uint)c.n, base, fraction))
        {
            continue;
        }
        float sum = 0.0f;
        for (uint corner = 0u; corner < 8u; ++corner)
        {
            const int3 at = base + int3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
            sum += HairVolumeCornerWeight(fraction.x, fraction.y, fraction.z, corner) *
                work[HairAirWorkRow(c, HairAirCellIndex(at, (uint)c.n), HAIR_AIR_WORK_VELOCITY)][axis];
        }
        velocity[axis] = sum;
    }
    return velocity;
}

// The bodies the air does not go through: the instance's capsules (the head's on the attach bone or the entity, the body's on
// its entity) and its mesh collider's field, at the frame's pose and the frame before's (their velocity).
struct HairAirBodies
{
    uint capsuleCount;
    float3 a[HAIR_MAX_COLLIDERS_PER_INSTANCE];
    float3 b[HAIR_MAX_COLLIDERS_PER_INSTANCE];
    float radius[HAIR_MAX_COLLIDERS_PER_INSTANCE];
    uint frame[HAIR_MAX_COLLIDERS_PER_INSTANCE]; // 0 the head's transform, 1 the body's
    float4x4 transform[3];                       // the head's, the body's, the field's
    float4x4 previous[3];
    bool hasField;
    HairMeshColliderGPU field;
};

HairAirBodies HairAirLoadBodies(HairAirContext c)
{
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
    HairAirBodies bodies = (HairAirBodies)0;
    float4x4 head = c.object.model;
    float4x4 headBefore = c.object.prevModel;
    if (c.instance.skinningInstanceSlot != HAIR_INVALID_INDEX && c.instance.attachBone != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<SkinningInstanceGPUInfo> infos = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
        StructuredBuffer<HairRootSkinMatrix> bones = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
        const SkinningInstanceGPUInfo info = infos[c.instance.skinningInstanceSlot];
        if (c.instance.attachBone < info.boneCount)
        {
            head = mul(bones[info.transformOffsetMatrices + c.instance.attachBone], c.object.model);
            headBefore = mul(bones[info.previousTransformOffsetMatrices + c.instance.attachBone], c.object.prevModel);
        }
    }
    bodies.transform[0] = head;
    bodies.previous[0] = headBefore;
    bodies.transform[1] = head;
    bodies.previous[1] = headBefore;
    if (c.instance.bodyObjectIndex != HAIR_INVALID_INDEX)
    {
        const PerObjectBuffer body = HairSimPreviousModel(perObject[c.instance.bodyObjectIndex], simPrevious[c.instance.bodyPreviousRow]);
        bodies.transform[1] = body.model;
        bodies.previous[1] = body.prevModel;
    }
    StructuredBuffer<HairColliderGPU> colliders = ResourceDescriptorHeap[HAIR_COLLIDERS];
    bodies.capsuleCount = min(c.instance.colliderCount, HAIR_MAX_COLLIDERS_PER_INSTANCE);
    for (uint k = 0u; k < HAIR_MAX_COLLIDERS_PER_INSTANCE; ++k)
    {
        if (k < bodies.capsuleCount)
        {
            const HairColliderGPU collider = colliders[c.instance.colliderBase + k];
            const uint frame = collider.frame == HAIR_COLLIDER_FRAME_BODY ? 1u : 0u;
            bodies.frame[k] = frame;
            bodies.a[k] = mul(float4(collider.a, 1.0f), bodies.transform[frame]).xyz;
            bodies.b[k] = mul(float4(collider.b, 1.0f), bodies.transform[frame]).xyz;
            bodies.radius[k] = collider.radius * HairModelScale(bodies.transform[frame]);
        }
    }
    bodies.transform[2] = c.object.model;
    bodies.previous[2] = c.object.prevModel;
    if (c.instance.meshColliderRow != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<HairMeshColliderGPU> meshColliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
        bodies.field = meshColliders[c.instance.meshColliderRow];
        bodies.hasField = (bodies.field.flags & (HAIR_MESH_COLLIDER_FLAG_READY | HAIR_MESH_COLLIDER_FLAG_MEASURE_ONLY)) == HAIR_MESH_COLLIDER_FLAG_READY;
        if (bodies.field.objectIndex != c.instance.perObjectIndex)
        {
            PerObjectBuffer fieldObject = perObject[bodies.field.objectIndex];
            if (bodies.field.previousRow != HAIR_INVALID_INDEX)
            {
                fieldObject = HairSimPreviousModel(fieldObject, simPrevious[bodies.field.previousRow]);
            }
            bodies.transform[2] = fieldObject.model;
            bodies.previous[2] = fieldObject.prevModel;
        }
    }
    return bodies;
}

// The signed distance from a point to the nearest body (negative inside), and that body's velocity at the point: its rigid
// motion over the frame (a skinned field's own deformation is left out).
float HairAirBodyGap(HairAirBodies bodies, HairAirContext c, float3 position, out float3 velocity)
{
    float gap = HAIR_MESH_FAR;
    uint nearest = 0u;
    for (uint k = 0u; k < bodies.capsuleCount; ++k)
    {
        float3 axisPoint;
        float parameter;
        const float d = HairCapsuleDistance(position, bodies.a[k], bodies.b[k], bodies.radius[k], axisPoint, parameter);
        if (d < gap)
        {
            gap = d;
            nearest = bodies.frame[k];
        }
    }
    if (bodies.hasField)
    {
        const float scale = HairModelScale(bodies.transform[2]);
        float3 gradient;
        uint cell;
        const float3 meshPoint = mul((float3x3)bodies.transform[2], position - bodies.transform[2][3].xyz) / max(scale * scale, 1.0e-12f);
        const float d = HairMeshFieldDistance(bodies.field, meshPoint, 1.0f, gradient, cell);
        if (d < HAIR_MESH_FAR && d * scale < gap)
        {
            gap = d * scale;
            nearest = 2u;
        }
    }
    // Where the point was in the frame before, carried with the nearest body: its local point through the previous transform.
    const float4x4 now = bodies.transform[nearest];
    const float scale = HairModelScale(now);
    const float3 local = mul((float3x3)now, position - now[3].xyz) / max(scale * scale, 1.0e-12f);
    const float3 before = mul(float4(local, 1.0f), bodies.previous[nearest]).xyz;
    velocity = c.sim.gridFrameSeconds > 0.0f ? (position - before) / c.sim.gridFrameSeconds : float3(0.0f, 0.0f, 0.0f);
    return gap;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairAirAdvectCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimGroup group;
    HairAirContext c;
    if (!HairAirLoad(groupId.x, group, c))
    {
        return;
    }
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    RWStructuredBuffer<float4> work = ResourceDescriptorHeap[HAIR_AIR_WORK];
    const bool moved = any(c.origin != c.oldOrigin);
    if (group.firstRank == 0u && groupIndex == 0u)
    {
        RWStructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
        gridStates[c.instanceIndex].airDisturbanceMax = 0u; // the measure pass's, for this step
    }
    for (uint local = groupIndex; local < group.count; local += 64u)
    {
        const uint cell = group.firstRank + local;
        const int3 at = HairAirCellOf(cell, (uint)c.n);
        float4 row = float4(0.0f, 0.0f, 0.0f, 0.0f);
        [unroll]
        for (uint axis = 0u; axis < 3u; ++axis)
        {
            const float3 face = HairAirFacePosition(c, at, axis);
            if (c.reset || HairAirFarFace(at.x, at.y, at.z, axis, c.n))
            {
                continue; // no disturbance
            }
            // Semi-Lagrangian: a midpoint backtrace through the whole air (the free air now plus the disturbance as the last
            // step left it), carrying the disturbance.
            const float3 first = HairAirOldVelocity(grid, c, face) + HairAirFree(c, face);
            const float3 middlePoint = face - 0.5f * c.seconds * first;
            const float3 middle = HairAirOldVelocity(grid, c, middlePoint) + HairAirFree(c, middlePoint);
            row[axis] = HairAirOldComponent(grid, c, axis, face - c.seconds * middle);
        }
        // phi: the last step's as the pressure solve's start, while the cells did not move.
        row.w = c.reset || moved ? 0.0f : work[HairAirWorkRow(c, cell, HAIR_AIR_WORK_VELOCITY)].w;
        work[HairAirWorkRow(c, cell, HAIR_AIR_WORK_VELOCITY)] = row;
    }
}

// The advected velocity at a cell's centre: the mean of its two faces each way (the upper ones are the next cells' lower).
float3 HairAirWorkCentre(RWStructuredBuffer<float4> work, HairAirContext c, int3 at)
{
    const float3 lower = work[HairAirWorkRow(c, HairAirCellIndex(at, (uint)c.n), HAIR_AIR_WORK_VELOCITY)].xyz;
    float3 upper;
    [unroll]
    for (uint axis = 0u; axis < 3u; ++axis)
    {
        const int3 next = at + HairAirAxis(axis);
        upper[axis] = any(next >= c.n) ? lower[axis] : work[HairAirWorkRow(c, HairAirCellIndex(next, (uint)c.n), HAIR_AIR_WORK_VELOCITY)][axis];
    }
    return 0.5f * (lower + upper);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairAirVorticityCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimGroup group;
    HairAirContext c;
    if (!HairAirLoad(groupId.x, group, c))
    {
        return;
    }
    RWStructuredBuffer<float4> work = ResourceDescriptorHeap[HAIR_AIR_WORK];
    const HairAirBodies bodies = HairAirLoadBodies(c);
    for (uint local = groupIndex; local < group.count; local += 64u)
    {
        const uint cell = group.firstRank + local;
        const int3 at = HairAirCellOf(cell, (uint)c.n);
        float3 vorticity = float3(0.0f, 0.0f, 0.0f);
        if (!HairAirFarCell(at.x, at.y, at.z, c.n))
        {
            // Central differences of the centres' velocities.
            const float3 dx = HairAirWorkCentre(work, c, at + int3(1, 0, 0)) - HairAirWorkCentre(work, c, at - int3(1, 0, 0));
            const float3 dy = HairAirWorkCentre(work, c, at + int3(0, 1, 0)) - HairAirWorkCentre(work, c, at - int3(0, 1, 0));
            const float3 dz = HairAirWorkCentre(work, c, at + int3(0, 0, 1)) - HairAirWorkCentre(work, c, at - int3(0, 0, 1));
            vorticity = float3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x) / (2.0f * c.voxel);
        }
        float3 bodyVelocity;
        const float gap = HairAirBodyGap(bodies, c, c.origin + ((float3)at + 0.5f) * c.voxel, bodyVelocity);
        work[HairAirWorkRow(c, cell, HAIR_AIR_WORK_VORTICITY)] = float4(vorticity, gap);
    }
}

bool HairAirSolid(RWStructuredBuffer<float4> work, HairAirContext c, int3 at)
{
    return work[HairAirWorkRow(c, HairAirCellIndex(at, (uint)c.n), HAIR_AIR_WORK_VORTICITY)].w < 0.0f;
}

// Vorticity confinement's acceleration at a cell's centre (Fedkiw, Stam and Jensen 2001): epsilon voxel (N x omega), N the
// unit gradient of |omega|. It gives back the small eddies the advection's interpolation smooths away.
float3 HairAirConfinement(RWStructuredBuffer<float4> work, HairAirContext c, int3 at)
{
    if (HairAirFarCell(at.x, at.y, at.z, c.n))
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    const float3 omega = work[HairAirWorkRow(c, HairAirCellIndex(at, (uint)c.n), HAIR_AIR_WORK_VORTICITY)].xyz;
    float3 gradient;
    [unroll]
    for (uint axis = 0u; axis < 3u; ++axis)
    {
        const int3 e = HairAirAxis(axis);
        gradient[axis] = length(work[HairAirWorkRow(c, HairAirCellIndex(at + e, (uint)c.n), HAIR_AIR_WORK_VORTICITY)].xyz) -
            length(work[HairAirWorkRow(c, HairAirCellIndex(at - e, (uint)c.n), HAIR_AIR_WORK_VORTICITY)].xyz);
    }
    const float size = length(gradient);
    return size > 1.0e-6f ? c.sim.airVorticity * c.voxel * cross(gradient / size, omega) : float3(0.0f, 0.0f, 0.0f);
}

// Stage 4 M3: the sponge's decay over the step of the disturbance on a cell's lower face along `axis`. Air that enters the grid
// comes from far away, where it is the free air: its disturbance must vanish there, which open sides at phi = 0 do not
// impose (a flow through the grid, in at one side and out at the other, is divergence-free, needs no pressure and is carried
// along itself without loss, so it never stops). In the HAIR_AIR_SPONGE_CELLS solved layers next to the far field, where the
// whole air (free plus disturbance, the advected field) flows inward across the nearest side, the disturbance decays at
// airSponge ((layers + 1 - layer) / layers)^2, layer 1 the outermost solved one (the face's nearer cell's). Air flowing out
// (a wake leaving) is left alone.
float HairAirSpongeFactor(RWStructuredBuffer<float4> work, HairAirContext c, int3 at, uint axis)
{
    if (!(c.sim.airSponge > 0.0f))
    {
        return 1.0f;
    }
    const int3 below = at - HairAirAxis(axis);
    const int3 lowest = min(at, below);
    const int3 highest = max(at, below);
    const int3 fromUpper = (c.n - 1) - highest;
    int layer = lowest.x;
    float3 inward = float3(1.0f, 0.0f, 0.0f);
    if (lowest.y < layer) { layer = lowest.y; inward = float3(0.0f, 1.0f, 0.0f); }
    if (lowest.z < layer) { layer = lowest.z; inward = float3(0.0f, 0.0f, 1.0f); }
    if (fromUpper.x < layer) { layer = fromUpper.x; inward = float3(-1.0f, 0.0f, 0.0f); }
    if (fromUpper.y < layer) { layer = fromUpper.y; inward = float3(0.0f, -1.0f, 0.0f); }
    if (fromUpper.z < layer) { layer = fromUpper.z; inward = float3(0.0f, 0.0f, -1.0f); }
    if (layer > (int)HAIR_AIR_SPONGE_CELLS)
    {
        return 1.0f;
    }
    const float3 face = HairAirFacePosition(c, at, axis);
    if (dot(HairAirWorkVelocity(work, c, face) + HairAirFree(c, face), inward) <= 0.0f)
    {
        return 1.0f;
    }
    const float depth = (float)((int)HAIR_AIR_SPONGE_CELLS + 1 - layer) / (float)HAIR_AIR_SPONGE_CELLS;
    return exp(-c.sim.airSponge * depth * depth * c.seconds);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairAirForcesCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimGroup group;
    HairAirContext c;
    if (!HairAirLoad(groupId.x, group, c))
    {
        return;
    }
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    RWStructuredBuffer<float4> work = ResourceDescriptorHeap[HAIR_AIR_WORK];
    const HairAirBodies bodies = HairAirLoadBodies(c);
    for (uint local = groupIndex; local < group.count; local += 64u)
    {
        const uint cell = group.firstRank + local;
        const int3 at = HairAirCellOf(cell, (uint)c.n);
        const float4 advected = work[HairAirWorkRow(c, cell, HAIR_AIR_WORK_VELOCITY)];
        [unroll]
        for (uint axis = 0u; axis < 3u; ++axis)
        {
            float value = advected[axis];
            const int3 below = at - HairAirAxis(axis);
            if (!HairAirFarFace(at.x, at.y, at.z, axis, c.n))
            {
                if (HairAirSolid(work, c, at) || HairAirSolid(work, c, below))
                {
                    // In a body: its own velocity, so no air goes through it (the disturbance that makes the air that).
                    const float3 face = HairAirFacePosition(c, at, axis);
                    float3 bodyVelocity;
                    HairAirBodyGap(bodies, c, face, bodyVelocity);
                    value = bodyVelocity[axis] - HairAirFree(c, face)[axis];
                }
                else
                {
                    value += c.seconds * 0.5f * (HairAirConfinement(work, c, at)[axis] + HairAirConfinement(work, c, below)[axis]);
                    value *= HairAirSpongeFactor(work, c, at, axis); // stage 4 M3
                }
            }
            grid[HairAirFluidRow(c, cell, axis)] = asuint(value);
        }
    }
}

// The divergence of the field in a cell, from its six faces (the fluid channels).
float HairAirDivergence(RWStructuredBuffer<uint> grid, HairAirContext c, int3 at, uint cell)
{
    float sum = 0.0f;
    [unroll]
    for (uint axis = 0u; axis < 3u; ++axis)
    {
        const uint next = HairAirCellIndex(at + HairAirAxis(axis), (uint)c.n);
        sum += asfloat(grid[HairAirFluidRow(c, next, axis)]) - asfloat(grid[HairAirFluidRow(c, cell, axis)]);
    }
    return sum / c.voxel;
}

// The same of the projected field's copy in Hair.AirWork.
float HairAirWorkDivergence(RWStructuredBuffer<float4> work, HairAirContext c, int3 at, uint cell)
{
    float sum = 0.0f;
    [unroll]
    for (uint axis = 0u; axis < 3u; ++axis)
    {
        const uint next = HairAirCellIndex(at + HairAirAxis(axis), (uint)c.n);
        sum += work[HairAirWorkRow(c, next, HAIR_AIR_WORK_VELOCITY)][axis] - work[HairAirWorkRow(c, cell, HAIR_AIR_WORK_VELOCITY)][axis];
    }
    return sum / c.voxel;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairAirPressureCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimGroup group;
    HairAirContext c;
    if (!HairAirLoad(groupId.x, group, c))
    {
        return;
    }
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    RWStructuredBuffer<float4> work = ResourceDescriptorHeap[HAIR_AIR_WORK];
    const uint colour = HAIR_AIR_SWEEP & 1u;
    const bool first = (HAIR_AIR_SWEEP >> 1u) == 0u;
    uint before = 0u;
    for (uint local = groupIndex; local < group.count; local += 64u)
    {
        const uint cell = group.firstRank + local;
        const int3 at = HairAirCellOf(cell, (uint)c.n);
        if ((uint)(at.x + at.y + at.z) % 2u != colour || HairAirFarCell(at.x, at.y, at.z, c.n) || HairAirSolid(work, c, at))
        {
            continue;
        }
        const float divergence = HairAirDivergence(grid, c, at, cell);
        if (first)
        {
            const float speed = divergence * c.voxel / HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT;
            before += (uint)min(speed * speed, (float)HAIR_SIM_METRIC_AIR_DIVERGENCE_CAP);
        }
        // sum over the fluid neighbours of (phi_n - phi) = voxel^2 divergence: a body's face is left as it is (no term), a
        // far-field cell's phi is 0.
        float sum = 0.0f;
        float count = 0.0f;
        for (uint k = 0u; k < 6u; ++k)
        {
            const int3 e = HairAirAxis(k >> 1u) * ((k & 1u) != 0u ? -1 : 1);
            const int3 neighbour = at + e;
            if (HairAirSolid(work, c, neighbour))
            {
                continue;
            }
            count += 1.0f;
            if (!HairAirFarCell(neighbour.x, neighbour.y, neighbour.z, c.n))
            {
                sum += work[HairAirWorkRow(c, HairAirCellIndex(neighbour, (uint)c.n), HAIR_AIR_WORK_VELOCITY)].w;
            }
        }
        if (count > 0.0f)
        {
            const uint row = HairAirWorkRow(c, cell, HAIR_AIR_WORK_VELOCITY);
            const float phi = work[row].w;
            work[row].w = phi + c.sim.airOverRelaxation * ((sum - c.voxel * c.voxel * divergence) / count - phi);
        }
    }
    if (first)
    {
        before = WaveActiveSum(before);
        if (WaveIsFirstLane())
        {
            RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
            InterlockedAdd(metrics[c.instanceIndex * HAIR_SIM_METRIC_COUNT + HAIR_SIM_METRIC_AIR_DIVERGENCE_BEFORE_SQUARES], before);
        }
    }
}

// u -= grad phi on every solved face, and the projected field copied to Hair.AirWork (the exchange reads it there while it
// writes the fluid channels).
[shader("compute")]
[numthreads(64, 1, 1)]
void HairAirProjectCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimGroup group;
    HairAirContext c;
    if (!HairAirLoad(groupId.x, group, c))
    {
        return;
    }
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    RWStructuredBuffer<float4> work = ResourceDescriptorHeap[HAIR_AIR_WORK];
    for (uint local = groupIndex; local < group.count; local += 64u)
    {
        const uint cell = group.firstRank + local;
        const int3 at = HairAirCellOf(cell, (uint)c.n);
        float3 projected;
        [unroll]
        for (uint axis = 0u; axis < 3u; ++axis)
        {
            const int3 below = at - HairAirAxis(axis);
            const uint row = HairAirFluidRow(c, cell, axis);
            float value = asfloat(grid[row]);
            if (!HairAirFarFace(at.x, at.y, at.z, axis, c.n) && !HairAirSolid(work, c, at) && !HairAirSolid(work, c, below))
            {
                const float upper = HairAirFarCell(at.x, at.y, at.z, c.n) ? 0.0f : work[HairAirWorkRow(c, cell, HAIR_AIR_WORK_VELOCITY)].w;
                const float lower = HairAirFarCell(below.x, below.y, below.z, c.n) ? 0.0f
                    : work[HairAirWorkRow(c, HairAirCellIndex(below, (uint)c.n), HAIR_AIR_WORK_VELOCITY)].w;
                value -= (upper - lower) / c.voxel;
                grid[row] = asuint(value);
            }
            projected[axis] = value;
        }
        const uint workRow = HairAirWorkRow(c, cell, HAIR_AIR_WORK_VELOCITY);
        work[workRow].x = projected.x;
        work[workRow].y = projected.y;
        work[workRow].z = projected.z;
    }
}

// The exchange with the hair, last: each solved face against the hair in the two cells either side, implicit and
// momentum-conserving (HairAirExchangeShare), so that the field the guides read is the air after it has given the hair what
// the hair's own implicit drag toward it takes (backward Euler: J = dt k (u' - v')). Its divergence is the next step's
// projection's to remove.
[shader("compute")]
[numthreads(64, 1, 1)]
void HairAirExchangeCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimGroup group;
    HairAirContext c;
    if (!HairAirLoad(groupId.x, group, c))
    {
        return;
    }
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    RWStructuredBuffer<float4> work = ResourceDescriptorHeap[HAIR_AIR_WORK];
    float lost = 0.0f; // N, along the free air relative to the hair (as M1's air_lost)
    for (uint local = groupIndex; local < group.count; local += 64u)
    {
        const uint cell = group.firstRank + local;
        const int3 at = HairAirCellOf(cell, (uint)c.n);
        [unroll]
        for (uint axis = 0u; axis < 3u; ++axis)
        {
            const int3 below = at - HairAirAxis(axis);
            if (HairAirFarFace(at.x, at.y, at.z, axis, c.n) || HairAirSolid(work, c, at) || HairAirSolid(work, c, below))
            {
                continue;
            }
            // The hair in the two cells either side of the face, as the face's.
            const uint rowA = (c.instance.gridCellBase + HairAirCellIndex(below, (uint)c.n)) * HAIR_GRID_CHANNELS;
            const uint rowB = (c.instance.gridCellBase + cell) * HAIR_GRID_CHANNELS;
            const int mass = asint(grid[rowA + HAIR_GRID_MASS]) + asint(grid[rowB + HAIR_GRID_MASS]);
            if (mass <= 0)
            {
                continue;
            }
            const float3 momentum = float3(
                (float)(asint(grid[rowA + HAIR_GRID_MOMENTUM]) + asint(grid[rowB + HAIR_GRID_MOMENTUM])),
                (float)(asint(grid[rowA + HAIR_GRID_MOMENTUM + 1u]) + asint(grid[rowB + HAIR_GRID_MOMENTUM + 1u])),
                (float)(asint(grid[rowA + HAIR_GRID_MOMENTUM + 2u]) + asint(grid[rowB + HAIR_GRID_MOMENTUM + 2u])));
            const float3 hair = momentum * (HAIR_GRID_VELOCITY_UNIT / (float)mass) + c.reference;
            const float3 face = HairAirFacePosition(c, at, axis);
            const float3 relative = HairAirWorkVelocity(work, c, face) + HairAirFree(c, face) - hair;
            const float ratio = 0.5f * (float)mass * c.kilogramsPerUnit / max(c.fluidMass, 1.0e-30f);
            float change;
            if ((c.sim.airFlags & HAIR_SIM_AIR_POROUS) != 0u)
            {
                // Stage 4 M3: the face's hair as a porous medium, its two cells' orientation tensor Q and fibre volume fraction
                // phi; the resistance tensor dt (k_across (I - Q) + k_along Q) with each rate at its part of the relative velocity
                // (across Q, along it) and the fibre array's drag at phi (HairDragArrayAcross / Along); the implicit exchange
                // solved as a 3x3 (HairAirExchangeTensor), of which this face takes its own component's row. Every face uses the
                // air and hair before the exchange, so this is the same implicit step a cell-centred 3x3 solve would take.
                // Step S10a: the faces' drag exposure: with per-guide exposure the orientation tensor was splatted weighted by it, so
                // its trace over the fibre volume is the mean (the tensor's own trace is 1 a fibre); otherwise the instance's.
                const float traceRaw = (float)(asint(grid[rowA + HAIR_GRID_ORIENTATION]) + asint(grid[rowB + HAIR_GRID_ORIENTATION]) +
                    asint(grid[rowA + HAIR_GRID_ORIENTATION + 1u]) + asint(grid[rowB + HAIR_GRID_ORIENTATION + 1u]) +
                    asint(grid[rowA + HAIR_GRID_ORIENTATION + 2u]) + asint(grid[rowB + HAIR_GRID_ORIENTATION + 2u]));
                const float volumeRaw = (float)max(asint(grid[rowA + HAIR_GRID_FIBRE_VOLUME]) + asint(grid[rowB + HAIR_GRID_FIBRE_VOLUME]), 0);
                const float exposure = (c.sim.airFlags & HAIR_SIM_AIR_GUIDE_EXPOSURE) != 0u
                    ? (volumeRaw > 0.0f ? saturate(traceRaw / volumeRaw) : c.instance.dragExposure) : c.instance.dragExposure;
                const HairSym3 q = HairAirOrientation(
                    (float)(asint(grid[rowA + HAIR_GRID_ORIENTATION]) + asint(grid[rowB + HAIR_GRID_ORIENTATION])),
                    (float)(asint(grid[rowA + HAIR_GRID_ORIENTATION + 1u]) + asint(grid[rowB + HAIR_GRID_ORIENTATION + 1u])),
                    (float)(asint(grid[rowA + HAIR_GRID_ORIENTATION + 2u]) + asint(grid[rowB + HAIR_GRID_ORIENTATION + 2u])),
                    (float)(asint(grid[rowA + HAIR_GRID_ORIENTATION + 3u]) + asint(grid[rowB + HAIR_GRID_ORIENTATION + 3u])),
                    (float)(asint(grid[rowA + HAIR_GRID_ORIENTATION + 4u]) + asint(grid[rowB + HAIR_GRID_ORIENTATION + 4u])),
                    (float)(asint(grid[rowA + HAIR_GRID_ORIENTATION + 5u]) + asint(grid[rowB + HAIR_GRID_ORIENTATION + 5u])));
                const float fraction = 0.5f * (float)max(asint(grid[rowA + HAIR_GRID_FIBRE_VOLUME]) + asint(grid[rowB + HAIR_GRID_FIBRE_VOLUME]), 0) *
                    c.fractionPerUnit;
                // The rates are those of the relative velocity the hair will see, the air's after the step against the hair as it
                // was (the guides read the field after it): fully implicit in the drag law as well, found by a few fixed-point
                // passes from the relative velocity before. (Taken at the speed before, the exchange took 1.6 times what the
                // hair's own drag then took in wind: form drag goes with the speed, and the air inside the groom slows a lot.)
                const float arrayAcross = HairDragArrayAcross(fraction);
                const float arrayAlong = HairDragArrayAlong(fraction);
                HairSym3 share = HairSym3Make(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
                float3 seen = relative;
                for (uint pass = 0u; pass < HAIR_AIR_EXCHANGE_PASSES; ++pass)
                {
                    const float3 along = float3(HairSym3Row(q, 0u, seen.x, seen.y, seen.z), HairSym3Row(q, 1u, seen.x, seen.y, seen.z),
                        HairSym3Row(q, 2u, seen.x, seen.y, seen.z));
                    const float rateAcross = HairDragRateAcrossIn(length(seen - along), c.instance.dragViscousRate * exposure, c.instance.dragReynoldsPerSpeed, arrayAcross);
                    const float rateAlong = HairDragRateAlongIn(length(along), c.instance.dragViscousRate * exposure, c.instance.dragReynoldsPerSpeed, arrayAlong);
                    share = HairAirExchangeTensor(HairAirDragTensor(q, rateAcross * c.seconds, rateAlong * c.seconds), ratio);
                    seen = relative - float3(HairSym3Row(share, 0u, relative.x, relative.y, relative.z), HairSym3Row(share, 1u, relative.x, relative.y, relative.z),
                        HairSym3Row(share, 2u, relative.x, relative.y, relative.z));
                }
                change = HairSym3Row(share, axis, relative.x, relative.y, relative.z);
            }
            else
            {
                const float rate = HairDragRateAcross(length(relative), c.instance.dragViscousRate * c.instance.dragExposure, c.instance.dragReynoldsPerSpeed);
                change = HairAirExchangeShare(rate * c.seconds, ratio) * relative[axis];
            }
            const uint row = HairAirFluidRow(c, cell, axis);
            grid[row] = asuint(work[HairAirWorkRow(c, cell, HAIR_AIR_WORK_VELOCITY)][axis] - change);
            const float3 flow = HairAirFree(c, face) - hair;
            const float flowSpeed = length(flow);
            lost += flowSpeed > 1.0e-4f ? c.fluidMass * change * flow[axis] / (flowSpeed * c.seconds) : 0.0f;
        }
    }
    lost = WaveActiveSum(lost);
    if (WaveIsFirstLane())
    {
        RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
        InterlockedAdd(metrics[c.instanceIndex * HAIR_SIM_METRIC_COUNT + HAIR_SIM_METRIC_AIR_LOST], (uint)(max(lost, 0.0f) / HAIR_SIM_METRIC_AIR_NEWTON_UNIT + 0.5f));
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void HairAirMeasureCS(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    HairSimGroup group;
    HairAirContext c;
    if (!HairAirLoad(groupId.x, group, c))
    {
        return;
    }
    RWStructuredBuffer<uint> grid = ResourceDescriptorHeap[HAIR_SIM_GRID];
    RWStructuredBuffer<float4> work = ResourceDescriptorHeap[HAIR_AIR_WORK];
    RWStructuredBuffer<HairGridStateGPU> gridStates = ResourceDescriptorHeap[HAIR_GRID_STATE];
    // The wake: about the first collider (the head), downwind of it in the free air at the grid's centre.
    const float3 gridCentre = c.origin + 0.5f * (float)c.n * c.voxel;
    const float3 freeCentre = HairAirFree(c, gridCentre);
    const float freeSpeed = length(freeCentre);
    float3 head = float3(0.0f, 0.0f, 0.0f);
    float headRadius = 0.0f;
    if (c.instance.colliderCount != 0u && freeSpeed > 0.1f)
    {
        const HairAirBodies bodies = HairAirLoadBodies(c);
        head = 0.5f * (bodies.a[0] + bodies.b[0]);
        headRadius = bodies.radius[0];
    }
    uint fluid = 0u;
    uint solid = 0u;
    uint squares = 0u;
    uint finalSquares = 0u;
    uint largest = 0u;
    float energy = 0.0f;
    uint fastest = 0u;
    uint wakeCells = 0u;
    int wakeSum = 0;
    for (uint local = groupIndex; local < group.count; local += 64u)
    {
        const uint cell = group.firstRank + local;
        const int3 at = HairAirCellOf(cell, (uint)c.n);
        if (HairAirFarCell(at.x, at.y, at.z, c.n))
        {
            continue;
        }
        if (HairAirSolid(work, c, at))
        {
            ++solid;
            continue;
        }
        ++fluid;
        // After the projection (Hair.AirWork's copy: what the pressure solve left) and after the exchange (the field).
        const float divergence = HairAirWorkDivergence(work, c, at, cell) * c.voxel / HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT;
        squares += (uint)min(divergence * divergence, (float)HAIR_SIM_METRIC_AIR_DIVERGENCE_CAP);
        largest = max(largest, (uint)min(abs(divergence) * 10.0f, 4.0e9f));
        const float finalDivergence = HairAirDivergence(grid, c, at, cell) * c.voxel / HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT;
        finalSquares += (uint)min(finalDivergence * finalDivergence, (float)HAIR_SIM_METRIC_AIR_DIVERGENCE_CAP);
        float3 centreVelocity;
        [unroll]
        for (uint axis = 0u; axis < 3u; ++axis)
        {
            const uint next = HairAirCellIndex(at + HairAirAxis(axis), (uint)c.n);
            centreVelocity[axis] = 0.5f * (asfloat(grid[HairAirFluidRow(c, cell, axis)]) + asfloat(grid[HairAirFluidRow(c, next, axis)]));
        }
        const float3 centre = c.origin + ((float3)at + 0.5f) * c.voxel;
        const float3 disturbance = centreVelocity; // the field is the disturbance
        energy += 0.5f * c.fluidMass * dot(disturbance, disturbance);
        fastest = max(fastest, (uint)min(length(disturbance) * 1000.0f, 4.0e9f));
        if (headRadius > 0.0f)
        {
            const float3 direction = freeCentre / freeSpeed;
            const float3 offset = centre - head;
            const float along = dot(offset, direction);
            if (along >= 1.5f * headRadius && along <= 3.5f * headRadius && length(offset - along * direction) <= headRadius)
            {
                ++wakeCells;
                wakeSum += (int)round(dot(centreVelocity + HairAirFree(c, centre), direction) / freeSpeed / HAIR_SIM_METRIC_AIR_UNIT);
            }
        }
    }
    fluid = WaveActiveSum(fluid);
    solid = WaveActiveSum(solid);
    squares = WaveActiveSum(squares);
    finalSquares = WaveActiveSum(finalSquares);
    largest = WaveActiveMax(largest);
    energy = WaveActiveSum(energy);
    fastest = WaveActiveMax(fastest);
    wakeCells = WaveActiveSum(wakeCells);
    wakeSum = WaveActiveSum(wakeSum);
    if (WaveIsFirstLane())
    {
        RWStructuredBuffer<uint> metrics = ResourceDescriptorHeap[HAIR_SIM_METRICS];
        const uint row = c.instanceIndex * HAIR_SIM_METRIC_COUNT;
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_AIR_FIELD_CELLS], fluid);
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_AIR_FIELD_SOLID], solid);
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_AIR_DIVERGENCE_SQUARES], squares);
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_AIR_DIVERGENCE_FINAL_SQUARES], finalSquares);
        InterlockedMax(metrics[row + HAIR_SIM_METRIC_AIR_DIVERGENCE_MAX], largest);
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_AIR_ENERGY], (uint)(energy / HAIR_SIM_METRIC_AIR_ENERGY_UNIT + 0.5f));
        InterlockedMax(metrics[row + HAIR_SIM_METRIC_AIR_SPEED_MAX], fastest);
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_AIR_WAKE_CELLS], wakeCells);
        InterlockedAdd(metrics[row + HAIR_SIM_METRIC_AIR_WAKE_SUM], asuint(wakeSum));
        InterlockedMax(gridStates[c.instanceIndex].airDisturbanceMax, fastest);
        if (group.firstRank == 0u && groupIndex == 0u)
        {
            InterlockedAdd(metrics[row + HAIR_SIM_METRIC_AIR_FIELD_STEPS], 1u);
            gridStates[c.instanceIndex].airOrigin = c.origin; // the field is now written at the grid's origin
        }
    }
}
