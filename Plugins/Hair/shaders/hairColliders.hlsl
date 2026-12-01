// Step S11d (docs/hair.md, "Colliders"): the scene's colliders this frame. One thread per row of Hair.SceneColliders
// (HairSceneColliderGPU, the CPU's), before the mesh field, grid, simulate and evaluate passes: its transform at the frame's start
// (the model the simulation bound the frame before, Hair.SimPrevious, as the instances' own: step S10e) and end, through its
// bone's palette when it has one, as poses and as the capsule's world ends; whether it moved, turned, or went further than the
// substeps follow; its travel; and the box it sweeps (both poses, the radius, the pose path's bulge off the chord). A field's
// corners stand for it. The simulate pass's guides read these through their instance's list (HairInstanceGPU::colliderListBase).

#include "HairShaders/hairCommon.hlsli"

#define HAIR_SCENE_COLLIDERS UintRootConstant0 // StructuredBuffer<HairSceneColliderGPU>
#define HAIR_COLLIDER_STATES UintRootConstant1 // RWStructuredBuffer<HairColliderStateGPU>
#define HAIR_MESH_COLLIDERS UintRootConstant2  // StructuredBuffer<HairMeshColliderGPU>
#define HAIR_SIM_PREVIOUS UintRootConstant3    // StructuredBuffer<HairSimPreviousRow>
#define HAIR_COLLIDER_COUNT UintRootConstant4  // rows this frame

#include "HairShaders/hairRootFrame.hlsli"
#include "HairShaders/hairColliders.hlsli"

[shader("compute")]
[numthreads(64, 1, 1)]
void HairColliderStatesCS(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint row = dispatchId.x;
    if (row >= HAIR_COLLIDER_COUNT)
    {
        return;
    }
    StructuredBuffer<HairSceneColliderGPU> definitions = ResourceDescriptorHeap[HAIR_SCENE_COLLIDERS];
    RWStructuredBuffer<HairColliderStateGPU> states = ResourceDescriptorHeap[HAIR_COLLIDER_STATES];
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    StructuredBuffer<HairSimPreviousRow> simPrevious = ResourceDescriptorHeap[HAIR_SIM_PREVIOUS];
    const HairSceneColliderGPU definition = definitions[row];

    PerObjectBuffer object = perObject[definition.objectIndex];
    if (definition.previousRow != HAIR_INVALID_INDEX)
    {
        object = HairSimPreviousModel(object, simPrevious[definition.previousRow]);
    }
    float4x4 transform = object.model;
    float4x4 previous = object.prevModel;
    if (definition.skinningInstanceSlot != HAIR_INVALID_INDEX && definition.bone != HAIR_INVALID_INDEX)
    {
        StructuredBuffer<SkinningInstanceGPUInfo> infos = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
        StructuredBuffer<HairRootSkinMatrix> bones = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
        const SkinningInstanceGPUInfo info = infos[definition.skinningInstanceSlot];
        if (definition.bone < info.boneCount)
        {
            transform = mul(bones[info.transformOffsetMatrices + definition.bone], object.model);
            previous = mul(bones[info.previousTransformOffsetMatrices + definition.bone], object.prevModel);
        }
    }
    const HairRodPose start = HairPoseOf(previous, float3(0.0f, 0.0f, 0.0f));
    const HairRodPose end = HairPoseOf(transform, float3(0.0f, 0.0f, 0.0f));
    const bool moved = HairTransformMoved(transform, previous);
    const bool posed = any((float3x3)transform != (float3x3)previous);

    HairColliderStateGPU state = (HairColliderStateGPU)0;
    state.kind = definition.kind;
    state.field = definition.field;
    state.startRotation = float4(start.rotation.v, start.rotation.w);
    state.startTranslation = start.translation;
    state.startScale = start.scale;
    state.endRotation = float4(end.rotation.v, end.rotation.w);
    state.endTranslation = end.translation;
    state.endScale = end.scale;
    state.teleport = distance(transform[3].xyz, previous[3].xyz);
    state.flags = (moved ? HAIR_COLLIDER_STATE_MOVED : 0u) | (posed ? HAIR_COLLIDER_STATE_POSED : 0u);
    float3 low;
    float3 high;
    float swell;
    if (definition.kind == HAIR_COLLIDER_KIND_FIELD)
    {
        // The field: its mesh space's origin at both ends; its box's corners for the travel and the swept box.
        StructuredBuffer<HairMeshColliderGPU> meshColliders = ResourceDescriptorHeap[HAIR_MESH_COLLIDERS];
        const HairMeshColliderGPU field = meshColliders[definition.field];
        const uint readiness = field.flags & (HAIR_MESH_COLLIDER_FLAG_READY | HAIR_MESH_COLLIDER_FLAG_MEASURE_ONLY);
        state.flags |= readiness == HAIR_MESH_COLLIDER_FLAG_READY ? HAIR_COLLIDER_STATE_READY : 0u;
        state.flags |= readiness == (HAIR_MESH_COLLIDER_FLAG_READY | HAIR_MESH_COLLIDER_FLAG_MEASURE_ONLY) ? HAIR_COLLIDER_STATE_FIELD_MEASURED : 0u;
        state.a0 = start.translation;
        state.a1 = end.translation;
        state.b0 = state.a0;
        state.b1 = state.a1;
        const float3 extent = float3(field.resolutionX, field.resolutionY, field.resolutionZ) * field.voxel;
        low = float3(1.0e30f, 1.0e30f, 1.0e30f);
        high = -low;
        float reach = 0.0f;
        float travel = 0.0f;
        for (uint corner = 0u; corner < 8u; ++corner)
        {
            const float3 local = field.origin + extent * float3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
            const float3 cornerStart = HairRodPoseApply(start, local);
            const float3 cornerEnd = HairRodPoseApply(end, local);
            low = min(low, min(cornerStart, cornerEnd));
            high = max(high, max(cornerStart, cornerEnd));
            reach = max(reach, max(distance(cornerStart, start.translation), distance(cornerEnd, end.translation)));
            if (moved)
            {
                travel = max(travel, distance(mul(float4(local, 1.0f), previous).xyz, mul(float4(local, 1.0f), transform).xyz));
            }
        }
        // Its own skinning this frame (mesh units: the furthest a proxy vertex went).
        const float skinned = field.travel * end.scale;
        state.travel = max(travel, skinned);
        state.skinTravel = skinned;
        state.flags |= field.travel != 0.0f ? HAIR_COLLIDER_STATE_MOVED : 0u;
        swell = posed ? HairBroadBulge(start.rotation, end.rotation, reach) : 0.0f;
    }
    else
    {
        state.flags |= HAIR_COLLIDER_STATE_READY;
        state.aLocal = definition.a;
        state.bLocal = definition.b;
        state.a0 = mul(float4(definition.a, 1.0f), previous).xyz;
        state.b0 = mul(float4(definition.b, 1.0f), previous).xyz;
        state.a1 = mul(float4(definition.a, 1.0f), transform).xyz;
        state.b1 = mul(float4(definition.b, 1.0f), transform).xyz;
        state.radius = definition.radius * HairModelScale(object.model); // (the entity's scale, as before step S11d)
        state.travel = moved ? max(distance(state.a0, state.a1), distance(state.b0, state.b1)) : 0.0f;
        low = min(min(state.a0, state.b0), min(state.a1, state.b1));
        high = max(max(state.a0, state.b0), max(state.a1, state.b1));
        swell = state.radius;
        if (posed)
        {
            const float reach = max(max(distance(state.a0, start.translation), distance(state.b0, start.translation)),
                max(distance(state.a1, end.translation), distance(state.b1, end.translation)));
            swell += HairBroadBulge(start.rotation, end.rotation, reach);
        }
    }
    state.sweptLow = low - swell;
    state.sweptHigh = high + swell;
    states[row] = state;
}
