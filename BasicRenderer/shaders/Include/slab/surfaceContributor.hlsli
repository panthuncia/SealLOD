#ifndef SLAB_SURFACE_CONTRIBUTOR_HLSLI
#define SLAB_SURFACE_CONTRIBUTOR_HLSLI

// materials.surface.write (docs/material/Slab_Implementation_Plan.md §4.6, P3.7): how a pass outside material evaluation
// (hair, SARP grass, future plugins) writes the canonical surface of a pixel. The contributor supplies per-pixel inputs;
// the material system encodes the V1 targets, the identity, the surface record and the slab header, so every writer of the
// surface also writes its header (the final-writer rule) and no contributor picks payload profiles or material rows by hand.
//
// Resources, all written (the materials module's Materials/SurfaceContract.h, WriteInterfaceResources): Builtin::Surface BaseColorOpacity, NormalRoughness, SpecularAo,
// Emissive, Motion, Identity, Records and SlabHeader. The payload targets are not written: a contributor's pixel has payload
// profile 0 and at most one closure, so lighting never reads them for it.
//
// Two paths:
//  - SURFACE_CONTRIBUTOR_PATH_SLAB, the material path: the inputs are one slab's (diffuse albedo, RGB F0, perceptual
//    roughness, normal). The pixel is a one-closure slab (header template Single, tier 0, SURFACE_FLAG_SLAB), lit from those
//    values alone (GetFragmentInfoCanonicalSurface).
//  - SURFACE_CONTRIBUTOR_PATH_DOMAIN, the domain path: a contributor with its own BSDF writes a guide projection of it in
//    the same fields, for the readers that need only that (denoisers, upscaler guides, AO), and lights the pixel itself.
//    Its header has the domain bit (layout 5, SlabMakeDomainHeader): generic lighting (deferred, stochastic, specular IBL)
//    skips it and adds only the stored emission (P5b.3). Hair's surface path is not a domain writer: its placeholder
//    material is a slab (hairSurfaceWrite.hlsli); its fibre BSDF lights the layered path, which writes no surface.
// Neither path names a material row: the record's materialTableIndex is SURFACE_CONTRIBUTOR_NO_MATERIAL_ROW
// (SARP_SURFACE_NO_MATERIAL_TABLE), and lighting uses OpenPBR defaults for what the V1 targets do not carry instead of
// another material's row (the slot-0 read hair and grass used to make).

#include "include/structs.hlsli"
#include "MaterialsShaders/include/slabStorage.hlsli"
#include "MaterialsShaders/include/slabTypes.hlsli"

#define SURFACE_CONTRIBUTOR_PATH_SLAB 0u
#define SURFACE_CONTRIBUTOR_PATH_DOMAIN 1u
// SARP_SURFACE_NO_MATERIAL_TABLE (include/SARP/RenderModule/Surface.h).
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

// The pixel's record index: its own, as material evaluation's (one record a pixel).
uint ContributorSurfaceRecordIndex(uint2 pixel)
{
    RWTexture2D<uint2> identity = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Identity)];
    uint width;
    uint height;
    identity.GetDimensions(width, height);
    return pixel.y * width + pixel.x;
}

void MaterialsWriteSurface(uint2 pixel, ContributorSurfaceInputs inputs)
{
    RWTexture2D<float4> baseColorOpacity = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity)];
    RWTexture2D<float4> normalRoughness = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
    RWTexture2D<float4> specularAo = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SpecularAo)];
    RWTexture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Emissive)];
    RWTexture2D<float2> motion = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Motion)];
    RWTexture2D<uint2> identity = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Identity)];
    RWStructuredBuffer<SARPSurfaceRecordV1> records = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Records)];
    RWTexture2D<uint> slabHeader = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];

    const bool slab = inputs.path == SURFACE_CONTRIBUTOR_PATH_SLAB;
    const uint flags = inputs.flags | (slab ? SURFACE_FLAG_SLAB : 0u);
    const uint payloadProfile = 0u;
    const uint recordIndex = ContributorSurfaceRecordIndex(pixel);

    baseColorOpacity[pixel] = float4(saturate(inputs.diffuseAlbedo), saturate(inputs.opacity));
    normalRoughness[pixel] = float4(inputs.normal, saturate(inputs.perceptualRoughness));
    specularAo[pixel] = float4(sqrt(saturate(inputs.f0)), saturate(inputs.ambientOcclusion)); // F0 square-root encoded (BF-21)
    emissive[pixel] = float4(inputs.emissive, 0.0f);
    motion[pixel] = inputs.motion;
    identity[pixel] = uint2(recordIndex, (inputs.semanticFamily & 0xffu) | ((payloadProfile & 0xffu) << 8u) | ((flags & 0xffffu) << 16u));

    SARPSurfaceRecordV1 record = (SARPSurfaceRecordV1)0;
    record.sourceObjectId = inputs.objectId;
    record.sourceMaterialId = inputs.materialId;
    record.materialTableIndex = SURFACE_CONTRIBUTOR_NO_MATERIAL_ROW;
    record.semanticFamilyAndPayload = (inputs.semanticFamily & 0xffffu) | ((payloadProfile & 0xffffu) << 16u);
    record.flags = flags;
    record.diagnosticReason = 0u;
    records[recordIndex] = record;

    // Every surface writer writes a header (P5b.3): a one-closure slab, or the domain's own.
    SlabStorageHeader header = SlabMakeDomainHeader();
    if (slab)
    {
        header = SlabMakeHeader(1u, SLAB_TEMPLATE_SINGLE, 0u);
    }
    slabHeader[pixel] = SlabEncodeHeader(header);
}

#endif // SLAB_SURFACE_CONTRIBUTOR_HLSLI
