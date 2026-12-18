#ifndef MATERIALS_MATERIAL_SURFACE_WRITE_FORM_HLSLI
#define MATERIALS_MATERIAL_SURFACE_WRITE_FORM_HLSLI

// materials.surface.write.records (SurfaceContract.h kRecordWriteInterface, kRecordWriteInclude; Materials_Overhaul_Plan.md §11.4,
// OP8.4): a contributor's full surface. A contributor whose program may give a complex pixel (several closures, a coat, a fuzz,
// extensions: ContributorProgram::recordWords, compiled with ContributorOptions::records) stores the fitted form its kernel
// returns, with a record from the pool's tail, as material evaluation stores a bin's pixel: the guide targets, the header, the
// record offset and the record (storage layout 9, surfaceRecord.hlsli), then the host's identity hook on the material path.
//
// Include order: materialSurfaceWrite.hlsli (the contributor inputs and the guide write), the program's file and
// materialKernel.hlsli (they size the form, surfaceForm.hlsli), then this file. It defines MATERIALS_RECORD_POOL_STORE and includes
// surfaceRecord.hlsli, which nothing before it may have included.
//
// Resources (SurfaceContract.h, RecordWriteInterfaceResources), beside materials.surface.write's: the RecordOffset target, the
// record pool and its cursor, which the host names through MaterialsHostSurfaceRecordTargets (below). The
// allocation is surfaceRecordAllocation.hlsli's, on the cursor's word 0 after the classification reset it: a contributor's pass
// runs after the frame's classification, and its words count toward the pool's growth like any tail writer's. A wave whose
// records do not fit stores its complex pixels as their simple projection.

#if !defined(MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI)
#error "materialSurfaceWriteForm.hlsli: include materialSurfaceWrite.hlsli first"
#endif
#if !defined(MATERIALS_FORM_MAX_CLOSURES)
#error "materialSurfaceWriteForm.hlsli: include the program's file and materialKernel.hlsli first (they size the form)"
#endif
#if defined(MATERIALS_SURFACE_RECORD_HLSLI)
#error "materialSurfaceWriteForm.hlsli: surfaceRecord.hlsli was included without the contributor's pool store"
#endif
#ifndef MATERIALS_CONTRIBUTOR_RECORD_WORDS
#error "materialSurfaceWriteForm.hlsli: the program has no records (ContributorProgram::recordWords, ContributorOptions::records)"
#endif

// Descriptor indices of the record targets a contributor stores a complex pixel's record through. The host implements
//   MaterialSurfaceRecordTargets MaterialsHostSurfaceRecordTargets()
// in MaterialsHost/materials_surface_records.hlsli, naming these three alone (a pipeline's slot scan follows calls by name, so a
// pass without records never declares them).
struct MaterialSurfaceRecordTargets
{
    uint recordOffset; // RWTexture2D<uint>
    uint recordPool;   // RWStructuredBuffer<uint>
    uint recordCursor; // RWStructuredBuffer<uint>, word 0
};

#include "MaterialsHost/materials_surface_records.hlsli"

static uint g_materialsContributorRecordPool = 0u;

void MaterialsContributorPoolStore(uint address, uint value)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[g_materialsContributorRecordPool];
    pool[address] = value;
}
#define MATERIALS_RECORD_POOL_STORE(address, value) MaterialsContributorPoolStore(address, value)

#include "MaterialsShaders/include/surfaceRecord.hlsli"

// Whether the encoder stores a tree as the simple pixel (MaterialsEncodeTree's test: one Slab closure, no extension, F90 from F0).
bool MaterialsContributorTreeSimple(MaterialsTree t)
{
    const MaterialsClosure first = t.closures[0];
    const float3 f90Error = abs(first.f90 - MaterialsF90FromF0(first.f0));
    return t.count == 0u || (t.count == 1u && first.kind == 0u && MaterialsClosureExtensionList(first) == 0u &&
        max(f90Error.x, max(f90Error.y, f90Error.z)) <= 1.0e-6f);
}

// The wave's records for its complex lanes (surfaceRecordAllocation.hlsli's rule, through the host's record targets). Every lane
// of the wave calls it.
bool MaterialsContributorAllocateRecord(MaterialSurfaceRecordTargets targets, bool complexPixel, out uint offset)
{
    offset = 0u;
    const uint complexLanes = WaveActiveCountBits(complexPixel);
    if (complexLanes == 0u)
    {
        return false;
    }
    const uint recordWords = MATERIALS_CONTRIBUTOR_RECORD_WORDS;
    const uint waveWords = ((complexLanes + MATERIALS_RECORD_BLOCK - 1u) / MATERIALS_RECORD_BLOCK) * MATERIALS_RECORD_BLOCK * recordWords;
    uint waveBase = 0u;
    if (WaveIsFirstLane())
    {
        RWStructuredBuffer<uint> cursor = ResourceDescriptorHeap[targets.recordCursor];
        InterlockedAdd(cursor[0], waveWords, waveBase);
    }
    waveBase = WaveReadLaneFirst(waveBase);
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[targets.recordPool];
    uint poolWords;
    uint poolStride;
    pool.GetDimensions(poolWords, poolStride);
    offset = MaterialsRecordOffset(waveBase, WavePrefixCountBits(complexPixel), recordWords);
    return complexPixel && waveBase + waveWords <= poolWords;
}

// Stores the fitted form at the pixel (store false: a lane with nothing to write, which still takes part in the wave's
// allocation). The inputs give the provenance and the motion; their slab fields are not read. The pixel is on the material path
// (SURFACE_CONTRIBUTOR_PATH_SLAB): lit from its header and record by the closure lighting.
void MaterialsWriteSurfaceForm(uint2 pixel, bool store, ContributorSurfaceInputs inputs, MaterialsForm form)
{
    const MaterialSurfaceRecordTargets recordTargets = MaterialsHostSurfaceRecordTargets();
    g_materialsContributorRecordPool = recordTargets.recordPool;
    MaterialsTree tree = MaterialsTreeFromForm(form);
    const bool complexPixel = store && !MaterialsContributorTreeSimple(tree);
    uint offset;
    const bool hasRecord = MaterialsContributorAllocateRecord(recordTargets, complexPixel, offset);
    if (!store)
    {
        return;
    }
    if (complexPixel && !hasRecord)
    {
        tree = MaterialsTreeSimpleProjection(tree);
    }
    const MaterialsEncodedSurface encoded = MaterialsEncodeTree(tree, offset);
    const MaterialSurfaceWriteTargets targets = MaterialsHostSurfaceWriteTargets();
    MaterialWriteSurfaceGuides(targets, pixel, encoded.baseColorOpacity, encoded.normalRoughness, encoded.specularAo, encoded.emissive,
        inputs.motion, encoded.header);
    if (encoded.recordWords > 0u)
    {
        RWTexture2D<uint> offsets = ResourceDescriptorHeap[recordTargets.recordOffset];
        offsets[pixel] = offset;
    }
#if defined(MATERIALS_HOST_SURFACE_IDENTITY)
    MaterialsHostWriteContributorIdentity(targets, pixel, ContributorSurfaceRecordIndex(targets, pixel), inputs.objectId,
        inputs.materialId, inputs.semanticFamily, inputs.flags, true);
#endif
}

#endif // MATERIALS_MATERIAL_SURFACE_WRITE_FORM_HLSLI
