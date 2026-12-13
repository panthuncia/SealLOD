#ifndef MATERIALS_MATERIAL_OVERLAY_HLSLI
#define MATERIALS_MATERIAL_OVERLAY_HLSLI

// The kernel's overlay source from the host's registered sources (Materials_Overhaul_Plan.md §7, OP7.1;
// Materials/OverlaySources.h). materialKernel.hlsli includes this, with MATERIALS_KERNEL_COMPOSE, when the host defines
// MATERIALS_OVERLAY_DISPATCH as the include path of its overlay dispatch (MaterialsPrograms/o_<id>.hlsli). It implements the
// kernel's MaterialsHostOverlaySource:
//
//   record   the instance's overlay record: (its object's stable scene id, MATERIALS_OVERLAY_RECORD_PROGRAM) in the per-instance
//            record table (module storage only; MaterialsHostStableSceneId); none: not composed
//   query    the host's MaterialsHostOverlayQuery (materialOverlayTypes.hlsli)
//   source   the generated dispatch over the registered sources: the source's surface, its distance and operator
//   weight   the record's policy (surfaceOverlayPolicy.hlsli), with the program's blend.height export for the height policy:
//            the host defines MATERIALS_OVERLAY_BLEND_HEIGHT as its EvaluateBlend index when the program has one
//
// A source's HLSL builds on MaterialsOverlaySample and MaterialsOverlayFormFromClosure below.

#include "MaterialsShaders/include/surfaceOverlayPolicy.hlsli"

#define MATERIALS_OVERLAY_RECORD_PROGRAM 0xFFFFFFFEu // Materials/OverlaySources.h kOverlayRecordProgram

struct MaterialsOverlaySample
{
    MaterialsForm source; // the source's surface (its shape's structure)
    float distance;       // the sample's signed distance below the source's surface (world units)
};

MaterialsOverlaySample MaterialsOverlaySampleNone()
{
    MaterialsOverlaySample o;
    o.source = MaterialsFormEmpty();
    o.distance = 0.0f;
    return o;
}

// A one-closure surface.
MaterialsForm MaterialsOverlayFormFromClosure(MaterialsClosure c)
{
    MaterialsForm f = MaterialsFormEmpty();
    c.weight = 1.0f;
    f.closures[0] = c;
    f.weight[0] = 1.0f;
    f.alive[0] = true;
    f.closureCount = 1u;
    f.nodeCount = 1u;
    f.root = 0;
    return f;
}

#include MATERIALS_OVERLAY_DISPATCH

// The sample's overlay record; false: its object has none.
bool MaterialsOverlayLoadRecord(MaterialsHostSample s, out MaterialsOverlayRecord r)
{
    r = (MaterialsOverlayRecord)0;
#if defined(MATERIALS_PROGRAM_STORAGE_MODULE)
    uint instanceRow;
    uint program;
    uint2 stableSceneId;
    if (!MaterialsHostStableSceneId(s, instanceRow, program, stableSceneId))
    {
        return false;
    }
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
#else
    return false;
#endif
}

bool MaterialsHostOverlaySource(MaterialsHostKernelInput input, MaterialsInstanceRow row, out MaterialsKernelOverlay o)
{
    o.source = MaterialsFormEmpty();
    o.op = 0u;
    o.weight = 0.0f;
    o.thickness = 0.0f;
    o.sourceId = 0u;
    const MaterialsHostSample s = MaterialsHostFetch(input, row, MATERIAL_PROGRAM::kRequirementsSurface);
    MaterialsOverlayRecord r;
    if (!MaterialsOverlayLoadRecord(s, r))
    {
        return false;
    }
    MaterialsOverlayQuery q;
    if (!MaterialsHostOverlayQuery(s, q))
    {
        return false;
    }
    MaterialsOverlaySample sample;
    uint op;
    if (!MaterialsOverlayDispatch(r.sourceId, q, r, sample, op))
    {
        return false;
    }
    float blendHeight = 0.0f;
#if defined(MATERIALS_OVERLAY_BLEND_HEIGHT)
    if (r.policy == MATERIALS_OVERLAY_POLICY_HEIGHT)
    {
        blendHeight = MATERIAL_PROGRAM::EvaluateBlend(s, row, MATERIALS_OVERLAY_BLEND_HEIGHT).x;
    }
#endif
    o.source = sample.source;
    o.op = op;
    o.weight = MaterialsOverlayWeight(r.policy, r.policyParams, sample.distance, blendHeight);
    o.thickness = r.thickness;
    o.sourceId = r.sourceId;
    return true;
}

#endif // MATERIALS_MATERIAL_OVERLAY_HLSLI
