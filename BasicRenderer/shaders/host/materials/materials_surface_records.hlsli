#ifndef HOST_MATERIALS_SURFACE_RECORDS_HLSLI
#define HOST_MATERIALS_SURFACE_RECORDS_HLSLI

// BasicRenderer's part of materials.surface.write.records (MaterialsShaders/include/materialSurfaceWriteForm.hlsli): the record
// targets a contributor's full surface stores through, by the Builtin::Surface names its graph registers the module's planes
// under (BrSurfaceNames.h), naming no other target: the pipeline's slot scan follows calls by name.
MaterialSurfaceRecordTargets MaterialsHostSurfaceRecordTargets()
{
    MaterialSurfaceRecordTargets targets;
    targets.recordOffset = ResourceDescriptorIndex(Builtin::Surface::RecordOffset);
    targets.recordPool = ResourceDescriptorIndex(Builtin::Surface::RecordPool);
    targets.recordCursor = ResourceDescriptorIndex(Builtin::Surface::RecordCursor);
    return targets;
}

#endif // HOST_MATERIALS_SURFACE_RECORDS_HLSLI
