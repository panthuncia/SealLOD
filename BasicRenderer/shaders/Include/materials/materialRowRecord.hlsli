#ifndef MATERIALS_MATERIAL_ROW_RECORD_HLSLI
#define MATERIALS_MATERIAL_ROW_RECORD_HLSLI

// A material table row's program record (BrMaterialPrograms.h: Builtin::MaterialPrograms::RowRecords), one per row, published in
// the materials module's program storage group, so a frame reads the records and the instance rows they name from one post.
//   binding         instance row + 1 (0: not bound), the program's bin, its Reyes bin, its voxel bin (~0: none yet)
//   proxyRow        the proxy's instance row + 1 (0: none), for a row whose program's Reyes patch, voxel variant or path
//                   tracing hit group is not live yet (Materials_Cutover.md stage 14b)
//   rayHitBin       the bin the row's reflection hits list under in the hit classification (~0: the fixed hit shade)
//   displacement    (displacement case, instance row, UV set, asuint(bound)) while the row's Reyes patches displace through its
//                   program: the UV set its displacement slice reads and the bound of its displacement in object units, so the
//                   dicing reads no material row for a program's displacement (OP6.4); 0 not
//   forwardBuckets  its program's forward raster buckets + 1 for unskinned and skinned geometry (0: the row's own), with
//                   BR_MATERIAL_FORWARD_BUCKET_HELD while held
//   coverage        (coverage case, raster sample bits) while the row is bound to a programmable coverage (OP6.3c); (0, 0) not
//   compose         1 while an object drawing the row opted into a Field source: its pixels list for the compose pass (OP7.6)
//   closedGates     the runtime gates its instance closes (ProgramRuntime::ClosedGates; D193 (b)): the generated code skips those
//                   layers; the path tracer's reorder hint carries them
// The raster buckets' flags are Builtin::MaterialPrograms::BucketFlags (one uint per published bucket).

#include "include/cbuffers.hlsli"

struct BrMaterialRowRecord
{
    uint4 binding;
    uint proxyRow;
    uint rayHitBin;
    uint4 displacement;
    uint2 forwardBuckets;
    uint2 coverage;
    uint compose;
    uint closedGates;
};

BrMaterialRowRecord BrLoadMaterialRowRecord(uint materialRow)
{
    StructuredBuffer<BrMaterialRowRecord> records = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::MaterialPrograms::RowRecords)];
    return records[materialRow];
}

// The rows the record table holds (the buffer's elements).
uint BrMaterialRowRecordCount()
{
    StructuredBuffer<BrMaterialRowRecord> records = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::MaterialPrograms::RowRecords)];
    uint rows;
    uint stride;
    records.GetDimensions(rows, stride);
    return rows;
}

#endif // MATERIALS_MATERIAL_ROW_RECORD_HLSLI
