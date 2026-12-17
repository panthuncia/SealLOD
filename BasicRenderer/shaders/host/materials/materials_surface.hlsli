#ifndef HOST_MATERIALS_SURFACE_HLSLI
#define HOST_MATERIALS_SURFACE_HLSLI

// BasicRenderer's part of the module's surface write (MaterialsShaders/include/surfaceTargets.hlsli): the contributor write's
// targets by the Builtin::Surface names its graph registers the module's targets under (BrSurfaceNames.h, generated
// BuiltinResources.h), the primary camera's view direction at a pixel, and the identity hook (OD22): the SARP canonical surface
// contract's identity (SARP include/SARP/RenderModule/Surface.h), which BasicRenderer writes beside every surface write. The module's own writes read the targets by the
// module's slots (Materials::Slot::*), which each evaluation pass maps to its classification's targets (these for the primary).
// A program's ray hit variant (PSO_CLOD_RAY_HIT) writes the hit surface, which its pass maps to the same slots, and sees along the
// hit's ray.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#if defined(PSO_CLOD_RAY_HIT)
#include "include/reflections/rayTracedReflectionHitRecord.hlsli"
// The hit buffer, MATERIALS_HOST_RAY_HITS_BUFFER.
#include "PerPassRootConstants/materialsHostRootConstants.h"
#endif

// The contributor write's targets (materials.surface.write: SurfaceContract.h WriteInterfaceResources), naming no other
// target: the pipeline's slot scan follows calls by name.
MaterialSurfaceWriteTargets MaterialsHostSurfaceWriteTargets()
{
    MaterialSurfaceWriteTargets targets;
    targets.baseColorOpacity = ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity);
    targets.normalRoughness = ResourceDescriptorIndex(Builtin::Surface::NormalRoughness);
    targets.specularAo = ResourceDescriptorIndex(Builtin::Surface::SpecularAo);
    targets.emissive = ResourceDescriptorIndex(Builtin::Surface::Emissive);
    targets.motion = ResourceDescriptorIndex(Builtin::Surface::Motion);
    targets.identity = ResourceDescriptorIndex(Builtin::Surface::Identity);
    targets.records = ResourceDescriptorIndex(Builtin::Surface::Records);
    targets.slabHeader = ResourceDescriptorIndex(Builtin::Surface::SlabHeader);
    return targets;
}

// The identity hook (MATERIALS_HOST_SURFACE_IDENTITY): a pixel's identity is identity.x, the index of its SARPSurfaceRecordV1
// (structs.hlsli; 32 bytes, kBrSurfaceRecordStride) in Records, and identity.y, the packed word below. SARP's
// SARPContributorAbiAudit checks the three values against SARP's Surface.h.
#define MATERIALS_HOST_SURFACE_IDENTITY 1
// SARP_SURFACE_FLAG_SLAB: lit as one slab from its stored diffuse and F0 (slabTypes.hlsli). The low 16 flag bits also travel
// in identity.y[31:16].
#define SURFACE_FLAG_SLAB (1u << 14u)
// SARP_SURFACE_PAYLOAD_SLAB_CLOSURE: Payload0/1 hold slab closure 1 (slabStorage.hlsli), as the slab header says.
#define SURFACE_PAYLOAD_SLAB_CLOSURE 5u
// SARP_SURFACE_NO_MATERIAL_TABLE: the record's materialTableIndex for a contributor's pixel (materials.surface.write names no
// material row).
#define SURFACE_CONTRIBUTOR_NO_MATERIAL_ROW 0xFFFFFFFFu

// A program bin pixel's identity as its resolve hands it on (MaterialsProgramPixel::identity): the indices its record is read
// from. The hook (materials_program_pixel.hlsli MaterialsHostWriteSurfaceIdentity) reads the record after the evaluation, so
// none of it is held across the program's sampling (as the terrain resolve read its identity after its sampling).
struct MaterialsHostSurfaceIdentity
{
    uint instanceTransformIndex; // the stable scene id's instance transform (ClodFetchStableSceneId)
    uint materialTableIndex;     // the material table row
};

// identity.y: the semantic family, the payload profile and the record's flags (the record's semanticFamilyAndPayload holds the
// family in its low and the payload profile in its high 16 bits).
uint BrSurfaceIdentityWord(SARPSurfaceRecordV1 record)
{
    return (record.semanticFamilyAndPayload & 0xffu) | (((record.semanticFamilyAndPayload >> 16u) & 0xffu) << 8u)
        | ((record.flags & 0xffffu) << 16u);
}

// Record flags a program's evaluation of this pixel adds to its identity: a custom surface node whose flags vary by pixel sets
// them while it evaluates (the terrain's glint (bit 12) and metallic workflow (bit 8), terrain_material_nodes.hlsli), and
// MaterialsHostWriteSurfaceIdentity ORs them into the row's.
static uint g_brSurfaceIdentityFlags = 0u;

// After a material evaluation writer's surface write (MaterialsHostWriteSurfaceIdentity): the pixel's identity and its record, in
// the targets the pass names under the module's export names (the primary surface, or a ray hit pass's). One record for the lanes of a wave whose records are
// equal, kept at the lowest of their pixel indices: the contract indexes records through identity.x, not by pixel, and a record
// a pixel was 32 of the 84 bytes material evaluation wrote a pixel. Each pass of the loop takes the first remaining lane's record
// and retires the lanes that match it; waves hold a few distinct records.
void BrWriteSurfaceIdentityRecord(uint2 pixel, SARPSurfaceRecordV1 record)
{
    record.flags |= g_brSurfaceIdentityFlags;
    RWTexture2D<uint2> surfaceIdentity = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Identity)];
    RWStructuredBuffer<SARPSurfaceRecordV1> surfaceRecords = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Records)];
    uint width;
    uint height;
    surfaceIdentity.GetDimensions(width, height);
    const uint recordIndex = pixel.y * width + pixel.x;
    const uint4 recordLo = uint4(record.sourceObjectId, record.sourceMaterialId);
    const uint4 recordHi = uint4(record.materialTableIndex, record.semanticFamilyAndPayload, record.flags, record.diagnosticReason);
    uint sharedRecordIndex = recordIndex;
    [loop]
    for (;;)
    {
        if (all(WaveReadLaneFirst(recordLo) == recordLo) && all(WaveReadLaneFirst(recordHi) == recordHi))
        {
            sharedRecordIndex = WaveActiveMin(recordIndex);
            break;
        }
    }
    surfaceIdentity[pixel] = uint2(sharedRecordIndex, BrSurfaceIdentityWord(record));
    if (sharedRecordIndex == recordIndex)
    {
        surfaceRecords[recordIndex] = record;
    }
}

// After a contributor's surface write (materials.surface.write): its provenance as the pixel's own record (one a pixel), with no
// material row and, on the slab path, the slab flag.
void MaterialsHostWriteContributorIdentity(MaterialSurfaceWriteTargets targets, uint2 pixel, uint recordIndex, uint2 objectId,
    uint2 materialId, uint semanticFamily, uint flags, bool slab)
{
    SARPSurfaceRecordV1 record = (SARPSurfaceRecordV1)0;
    record.sourceObjectId = objectId;
    record.sourceMaterialId = materialId;
    record.materialTableIndex = SURFACE_CONTRIBUTOR_NO_MATERIAL_ROW;
    record.semanticFamilyAndPayload = semanticFamily & 0xffffu; // payload profile 0
    record.flags = flags | (slab ? SURFACE_FLAG_SLAB : 0u);
    record.diagnosticReason = 0u;
    RWTexture2D<uint2> identity = ResourceDescriptorHeap[targets.identity];
    RWStructuredBuffer<SARPSurfaceRecordV1> records = ResourceDescriptorHeap[targets.records];
    identity[pixel] = uint2(recordIndex, BrSurfaceIdentityWord(record));
    records[recordIndex] = record;
}

// The view direction through the pixel's centre, as the deferred pass reconstructs it (no depth needed: the camera's
// projection has no skew).
float3 MaterialsHostSurfaceView(uint2 pixel)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
#if defined(PSO_CLOD_RAY_HIT)
    // A program's ray hit variant (stage 7): the hit is seen along its ray.
    StructuredBuffer<CLodRtReflectionHit> hits = ResourceDescriptorHeap[MATERIALS_HOST_RAY_HITS_BUFFER];
    return -hits[pixel.y * perFrame.screenResX + pixel.x].direction;
#else
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    const Camera camera = cameras[perFrame.mainCameraIndex];
    float2 uv = (float2(pixel) + 0.5f) / float2(perFrame.screenResX, perFrame.screenResY);
    uv.y = 1.0f - uv.y;
    const float2 ndc = uv * 2.0f - 1.0f;
    const float3 towardViewerVS = -normalize(float3(ndc.x * camera.projectionInverse[0][0], ndc.y * camera.projectionInverse[1][1], -1.0f));
    return normalize(mul(float4(towardViewerVS, 0.0f), camera.viewInverse).xyz);
#endif
}

#endif // HOST_MATERIALS_SURFACE_HLSLI
