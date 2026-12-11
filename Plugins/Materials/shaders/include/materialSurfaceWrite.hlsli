#ifndef MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI
#define MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI

// materials.surface.write (SurfaceContract.h kWriteInterface, kWriteInclude; docs/material/Slab_Implementation_Plan.md §4.6,
// P3.7): how a pass outside material evaluation (hair, SARP grass, future plugins) writes the canonical surface of a pixel.
// The contributor supplies per-pixel inputs; the module encodes the guide targets, the identity, the surface record and the
// slab header, so every writer of the surface also writes its header (the final-writer rule) and no contributor picks payload
// profiles or material rows by hand.
//
// Resources, all written (SurfaceContract.h, WriteInterfaceResources): the BaseColorOpacity, NormalRoughness, SpecularAo,
// Emissive, Motion, Identity, Records and SlabHeader targets, which the host names through MaterialsHostSurfaceWriteTargets
// (surfaceTargets.hlsli). A contributor's pixel is simple or domain (storage layout 7, docs/material/Materials_Storage_Layout.md),
// so it has no record offset or pool record.
//
// Two paths:
//  - SURFACE_CONTRIBUTOR_PATH_SLAB, the material path: the inputs are one slab's (diffuse albedo, RGB F0, perceptual
//    roughness, normal). The pixel is a simple slab (MATERIALS_HEADER_SIMPLE_SLAB, SURFACE_FLAG_SLAB), lit from those values
//    alone (GetFragmentInfoCanonicalSurface); its EON sigma (Emissive.a) is 0.
//  - SURFACE_CONTRIBUTOR_PATH_DOMAIN, the domain path: a contributor with its own BSDF writes a guide projection of it in
//    the same fields, for the readers that need only that (denoisers, upscaler guides, AO), and lights the pixel itself.
//    Its header has the domain bit (MATERIALS_HEADER_DOMAIN_PIXEL): generic lighting (deferred, stochastic, specular IBL)
//    skips it and adds only the stored emission (P5b.3).
// Neither path names a material row: the record's materialTableIndex is SURFACE_CONTRIBUTOR_NO_MATERIAL_ROW
// (SARP_SURFACE_NO_MATERIAL_TABLE), and lighting uses OpenPBR defaults for what the guide targets do not carry instead of
// another material's row.

#include "MaterialsShaders/include/slabTypes.hlsli"
#include "MaterialsShaders/include/surfaceHeader.hlsli"
#include "MaterialsShaders/include/materialSurfaceIdentity.hlsli"

#define SURFACE_CONTRIBUTOR_PATH_SLAB 0u
#define SURFACE_CONTRIBUTOR_PATH_DOMAIN 1u
// SARP_SURFACE_NO_MATERIAL_TABLE (SARP's include/SARP/RenderModule/Surface.h; SARP's SARPContributorAbiAudit checks the two).
#define SURFACE_CONTRIBUTOR_NO_MATERIAL_ROW 0xFFFFFFFFu

struct ContributorSurfaceInputs
{
    // Provenance, carried into the surface record. semanticFamily and flags are SARPSurfaceV1 values (Surface.h); flags
    // are the source's (two-sided, vertex colour, ...): the path's own flag is added here.
    uint2 objectId;
    uint2 materialId;
    uint semanticFamily;
    uint flags;
    uint path;

    float3 normal;            // unit, world space
    float3 diffuseAlbedo;
    float opacity;
    float3 f0;
    float perceptualRoughness;
    float ambientOcclusion;
    float3 emissive;
    float2 motion;            // NDC delta, as material evaluation writes it
};

ContributorSurfaceInputs MakeContributorSurfaceInputs(uint path)
{
    ContributorSurfaceInputs inputs = (ContributorSurfaceInputs)0;
    inputs.path = path;
    inputs.normal = float3(0.0f, 0.0f, 1.0f);
    inputs.opacity = 1.0f;
    inputs.f0 = 0.04f.xxx;
    inputs.perceptualRoughness = 0.5f;
    inputs.ambientOcclusion = 1.0f;
    return inputs;
}

// The pixel's record index: its own (one record a pixel; material evaluation shares one per wave instead).
uint ContributorSurfaceRecordIndex(MaterialSurfaceWriteTargets targets, uint2 pixel)
{
    RWTexture2D<uint2> identity = ResourceDescriptorHeap[targets.identity];
    uint width;
    uint height;
    identity.GetDimensions(width, height);
    return pixel.y * width + pixel.x;
}

uint ContributorSurfaceRecordIndex(uint2 pixel)
{
    return ContributorSurfaceRecordIndex(MaterialsHostSurfaceWriteTargets(), pixel);
}

void MaterialsWriteSurface(uint2 pixel, ContributorSurfaceInputs inputs)
{
    const MaterialSurfaceWriteTargets targets = MaterialsHostSurfaceWriteTargets();
    const bool slab = inputs.path == SURFACE_CONTRIBUTOR_PATH_SLAB;
    const uint flags = inputs.flags | (slab ? SURFACE_FLAG_SLAB : 0u);
    const uint payloadProfile = 0u;
    const uint recordIndex = ContributorSurfaceRecordIndex(targets, pixel);

    // Every surface writer writes a header (P5b.3): a simple slab, or the domain's own.
    MaterialWriteSurfaceGuides(targets, pixel, float4(saturate(inputs.diffuseAlbedo), saturate(inputs.opacity)),
        float4(inputs.normal, saturate(inputs.perceptualRoughness)),
        float4(sqrt(saturate(inputs.f0)), saturate(inputs.ambientOcclusion)), // F0 square-root encoded (BF-21)
        float4(inputs.emissive, 0.0f), inputs.motion, slab ? MATERIALS_HEADER_SIMPLE_SLAB : MATERIALS_HEADER_DOMAIN_PIXEL);

    RWTexture2D<uint2> identity = ResourceDescriptorHeap[targets.identity];
    RWStructuredBuffer<MaterialSurfaceRecord> records = ResourceDescriptorHeap[targets.records];
    identity[pixel] = uint2(recordIndex, MaterialSurfaceIdentityWord(inputs.semanticFamily, payloadProfile, flags));

    MaterialSurfaceRecord record = (MaterialSurfaceRecord)0;
    record.sourceObjectId = inputs.objectId;
    record.sourceMaterialId = inputs.materialId;
    record.materialTableIndex = SURFACE_CONTRIBUTOR_NO_MATERIAL_ROW;
    record.semanticFamilyAndPayload = (inputs.semanticFamily & 0xffffu) | ((payloadProfile & 0xffffu) << 16u);
    record.flags = flags;
    record.diagnosticReason = 0u;
    records[recordIndex] = record;
}

#endif // MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI
