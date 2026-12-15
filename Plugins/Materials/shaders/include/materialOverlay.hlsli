#ifndef MATERIALS_MATERIAL_OVERLAY_HLSLI
#define MATERIALS_MATERIAL_OVERLAY_HLSLI

// The host's Field overlay sources (Materials_Overhaul_Plan.md §7, OP7.1, OP7.6; Materials/OverlaySources.h) in the compose pass
// (materialOverlayCompose.hlsl with MATERIALS_COMPOSE_FIELD): the host defines MATERIALS_OVERLAY_DISPATCH as the include path of
// its overlay dispatch (MaterialsPrograms/o_<id>.hlsli), which this includes, and the pass reads
//
//   record   the object's overlay record: (its stable scene id, MATERIALS_OVERLAY_RECORD_PROGRAM) in the per-instance record
//            table (module storage); none: not composed
//   weight   the dispatch's distance (MaterialsOverlayDistance) and the record's policy (surfaceOverlayPolicy.hlsli), within the
//            source's near limit (MaterialsOverlayNearLimit)
//   source   only where the weight is above 0 (the blend study's R1): the dispatch's surface (MaterialsOverlaySurface)
//
// A source's HLSL builds on MaterialsTreeFromClosure (surfaceForm.hlsli) for one closure.

#include "MaterialsShaders/include/materialOverlayTypes.hlsli"
#include "MaterialsShaders/include/surfaceOverlayPolicy.hlsli"
#include "MaterialsShaders/include/materialDynamicRecord.hlsli"

#define MATERIALS_OVERLAY_RECORD_PROGRAM 0xFFFFFFFEu // Materials/OverlaySources.h kOverlayRecordProgram

#include MATERIALS_OVERLAY_DISPATCH

// The object's overlay record; false: it has none.
bool MaterialsOverlayFindRecord(uint2 stableSceneId, out MaterialsOverlayRecord r)
{
    r = (MaterialsOverlayRecord)0;
    StructuredBuffer<uint4> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::InstanceRecords)];
    const uint first = MaterialsFindInstanceRecord(table, 0u, stableSceneId, MATERIALS_OVERLAY_RECORD_PROGRAM);
    if (first == MATERIALS_INSTANCE_RECORD_EMPTY)
    {
        return false;
    }
    StructuredBuffer<uint4> records = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Dynamic)];
    const uint4 head = records[first];
    r.sourceId = head.x;
    r.policy = head.y;
    r.flags = head.z;
    r.thickness = asfloat(head.w);
    r.policyParams = asfloat(records[first + 1u]);
    r.a = asfloat(records[first + 2u]);
    r.b = asfloat(records[first + 3u]);
    return true;
}

// The record's source's weight at the query (above 0) and its operator; false: not composed here (beyond the near limit, no
// source, the w = 0 endpoint). The weight comes first: a pixel the policy gives 0 keeps its surface and evaluates no source
// surface.
// policyDistance: the distance the policy ramped (MaterialsOverlayPolicyDistance; for ViewDepth, along the view ray to the source).
bool MaterialsOverlayWeightAt(MaterialsOverlayRecord r, MaterialsOverlayQuery q, out float weight, out uint op, out float policyDistance)
{
    weight = 0.0f;
    op = 0u;
    policyDistance = 0.0f;
    if (!(q.linearDepth <= MaterialsOverlayNearLimit(r.sourceId)))
    {
        return false;
    }
    float distance;
    float3 normal;
    if (!MaterialsOverlayDistance(r.sourceId, q, r, distance, normal, op))
    {
        return false;
    }
    policyDistance = MaterialsOverlayPolicyDistance(r.policy, distance, normal, q.viewWS);
    weight = MaterialsOverlayWeight(r.policy, r.policyParams, policyDistance);
    return weight > 0.0f;
}

bool MaterialsOverlayWeightAt(MaterialsOverlayRecord r, MaterialsOverlayQuery q, out float weight, out uint op)
{
    float policyDistance;
    return MaterialsOverlayWeightAt(r, q, weight, op, policyDistance);
}

// The record's source's surface at the query; false: none here.
bool MaterialsOverlaySourceAt(MaterialsOverlayRecord r, MaterialsOverlayQuery q, out MaterialsTree source)
{
    return MaterialsOverlaySurface(r.sourceId, q, r, source) && source.count > 0u;
}

// Both: the weight, then the surface only where it is above 0.
bool MaterialsOverlayEvaluate(MaterialsOverlayRecord r, MaterialsOverlayQuery q, out float weight, out uint op, out MaterialsTree source)
{
    source = MaterialsTreeEmpty();
    return MaterialsOverlayWeightAt(r, q, weight, op) && MaterialsOverlaySourceAt(r, q, source);
}

#endif // MATERIALS_MATERIAL_OVERLAY_HLSLI
