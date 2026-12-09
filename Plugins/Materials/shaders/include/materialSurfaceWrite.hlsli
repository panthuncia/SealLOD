#ifndef MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI
#define MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI

// The surface material evaluation writes (Materials_Module_Plan.md stage 8), in storage layout 7
// (docs/material/Materials_Storage_Layout.md; docs/material/Materials_Renderer_Storage.md): the guide targets, the header, a
// complex pixel's record offset and its record in the per-frame pool, the pixel's identity and its SARP record
// (SurfaceContract.h's kEvaluationWrite targets). The writers are material evaluation (materialEvaluation.hlsli) and the
// host's terrain region evaluation, which writes through MaterialWriteSurfaceSample too (MM7).
//
// This is the transitional writer: until the compiled kernel replaces it (OP5), the surface comes from the material's OpenPBR
// inputs as before. A pixel with no coat, fuzz, glint or registered kind is simple: its targets are written directly, with
// header MATERIALS_HEADER_SIMPLE_SLAB. Any other pixel builds its canonical tree directly (MaterialSurfaceTree),
//     Layer(Weight(fuzz, w_f), Layer(Weight(coat, C), base))     (absent tops left out)
// folds its emission at the view (N8) and stores it with MaterialsEncodeTree.
//
// Record allocation: one atomic per wave on the pool's cursor (the tail-region mechanism of the storage spike, OD4). The
// wave's complex lanes share a record size R, the largest of their record sizes, and take records 0..k-1 of the wave's blocks
// of 32. The pool holds SurfaceContract.h's kRecordPoolWordsPerPixel words per pixel; a wave whose records do not fit stores
// its complex pixels as their simple projection (closure 0 alone). Per-bin prefix-sum addressing waits for compiled programs
// with a compile-time R (stage 3).
//
// The host implements MaterialsHostSurfaceTarget and MaterialsHostSurfaceView (surfaceTargets.hlsli). The evaluation passes
// declare the closure tables (the emission fold reads them).

// The transitional surface holds at most 3 closures (base, coat, fuzz): its tree and encoder are sized for 3, not the format's 4
// (fewer slots and term slots; Materials_Renderer_Storage.md §5).
#if !defined(MATERIALS_FORM_MAX_CLOSURES)
#define MATERIALS_FORM_MAX_CLOSURES 3
#endif
#include "MaterialsShaders/include/materialSurface.hlsli"
#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"

void MaterialSurfacePoolStore(uint address, uint value)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORD_POOL)];
    pool[address] = value;
}
#define MATERIALS_RECORD_POOL_STORE(address, value) MaterialSurfacePoolStore(address, value)

#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"

// A pixel's record (SARPSurfaceRecordV1's layout, 32 bytes: surface::kRecordStride).
struct MaterialSurfaceRecord
{
    uint2 sourceObjectId;
    uint2 sourceMaterialId;
    uint materialTableIndex;
    uint semanticFamilyAndPayload;
    uint flags;
    uint diagnosticReason;
};

// The transitional surface of a complex pixel as its canonical tree, built directly (no form, nothing indexed at run time).
// Preorder: the fuzz (if any), the coat (if any), the base last.
MaterialsTree MaterialSurfaceTree(MaterialInputs material, SlabMaterialBase base, SlabMaterialInfo slabRow, bool hasCoat, bool hasFuzz, bool hasGlint)
{
    MaterialsTree t = MaterialsTreeEmpty();
    const uint n = 1u + (hasCoat ? 1u : 0u) + (hasFuzz ? 1u : 0u);
    t.count = n;
    t.coverage = saturate(material.opacity);
    t.occlusion = saturate(material.ambientOcclusion);

    // The base: as forward and ray hits build it (MakeSlabMaterialBase); a registered kind (P5b.5) takes its record from the
    // slab row.
    MaterialsClosure c = MaterialsDefaultClosure();
    c.kind = slabRow.extensionKind;
    c.diffuseAlbedo = base.diffuseAlbedo;
    c.f0 = base.f0;
    c.f90 = MaterialsF90FromF0(base.f0);
    c.roughness = saturate(material.roughness);
    c.diffuseRoughness = base.diffuseRoughness;
    c.normal = normalize(material.normalWS);
    c.emission = material.emissive;
    c.record = asfloat(uint4(slabRow.extensionRecord[0], slabRow.extensionRecord[1], slabRow.extensionRecord[2], slabRow.extensionRecord[3]));
    uint4 glintWords = 0u.xxxx;
    if (hasGlint)
    {
        // The glint (P5b.2) at the pixel's UV footprint, the visibility buffer's gradients; full strength.
        c.flags |= MATERIALS_CLOSURE_GLINT;
        glintWords = SlabEncodeGlint(SlabGlintPrepare(SlabUnpackGlintParameters(material.glintParameters), material.glintUv,
            material.glintDUVdx, material.glintDUVdy));
    }

    // The coat: a medium slab, T(1) = sqrt(coat_color) for one passage (OpenPBR's coat_color is the round trip;
    // MaterialDescriptionLowering), F0 from coat_ior, its own roughness and normal, present with coverage coat_weight.
    MaterialsClosure coat = MaterialsDefaultClosure();
    coat.flags = MATERIALS_CLOSURE_MEDIUM;
    coat.diffuseAlbedo = 0.0f.xxx;
    coat.mediumTransmittance = sqrt(saturate(material.coatColor));
    coat.mediumDistance = 1.0f;
    coat.crossing = 1.0f;
    coat.f0 = base.coatF0.xxx;
    coat.f90 = MaterialsF90FromF0(coat.f0);
    coat.roughness = saturate(material.coatRoughness);
    coat.normal = normalize(material.coatNormalWS);

    // The fuzz layer (P5b.1), present with weight fuzz_weight, on the top interface beneath it.
    MaterialsClosure fuzz = MaterialsDefaultClosure();
    fuzz.kind = 1u;
    fuzz.diffuseAlbedo = saturate(material.fuzzColor);
    fuzz.roughness = saturate(material.fuzzRoughness);
    fuzz.normal = hasCoat ? coat.normal : c.normal;
    fuzz.crossing = 1.0f;
    fuzz.emission = 0.0f.xxx;

    // Closures, weights and the Layers: Layer(fuzz, Layer(coat, base)), absent tops left out. Every split's weight is 1.
    const float coatWeight = saturate(material.coatWeight);
    const float fuzzWeight = saturate(material.fuzzWeight);
    if (n == 1u)
    {
        t.closures[0] = c;
        t.glintWords[0] = glintWords;
        t.weight[0] = 1.0f;
    }
    else if (n == 2u)
    {
        if (hasFuzz)
        {
            t.closures[0] = fuzz;
        }
        else
        {
            t.closures[0] = coat;
        }
        t.closures[1] = c;
        t.glintWords[1] = glintWords;
        t.weight[0] = hasFuzz ? fuzzWeight : coatWeight;
        t.weight[1] = 1.0f;
        t.weight[MaterialsTreeSlot(0u, 1u)] = 1.0f;
        MaterialsTreeSetSplit(t, 0u, 1u, 0u, true);
    }
#if MATERIALS_TREE_CLOSURES > 2
    else
    {
        t.closures[0] = fuzz;
        t.closures[1] = coat;
        t.closures[2] = c;
        t.glintWords[2] = glintWords;
        t.weight[0] = fuzzWeight;
        t.weight[1] = coatWeight;
        t.weight[2] = 1.0f;
        t.weight[MaterialsTreeSlot(0u, 2u)] = 1.0f;
        t.weight[MaterialsTreeSlot(1u, 2u)] = 1.0f;
        MaterialsTreeSetSplit(t, 0u, 2u, 0u, true);
        MaterialsTreeSetSplit(t, 1u, 2u, 1u, true);
    }
#endif
    return t;
}

// The record words MaterialsEncodeTree writes for the transitional tree (Materials_Storage_Layout.md §4): the shape word, a
// fraction word per split, the payloads, the extra bases and the glint. The fuzz shares the normal of the interface beneath
// it and the guide closure is the coat when there is one, so the only extra basis is the base's normal when it differs from the
// coat's (the encoder's 1e-6 rule, counted with a margin so the size is never short).
uint MaterialSurfaceRecordWords(bool hasCoat, bool hasFuzz, bool hasGlint, bool registered, float3 normal, float3 coatNormal)
{
    const uint n = 1u + (hasCoat ? 1u : 0u) + (hasFuzz ? 1u : 0u);
    uint words = 1u + (n - 1u);
    words += registered ? MATERIALS_RECORD_REGISTERED_WORDS : MATERIALS_RECORD_SLAB_WORDS;
    words += hasCoat ? MATERIALS_RECORD_SLAB_WORDS : 0u;
    words += hasFuzz ? MATERIALS_RECORD_FUZZ_WORDS : 0u;
    words += hasCoat && dot(normalize(coatNormal), normalize(normal)) < 1.0f - 0.5e-6f ? 1u : 0u; // a margin over the encoder's test
    words += hasGlint ? MATERIALS_RECORD_GLINT_WORDS : 0u;
    return words;
}

void MaterialWriteSurfaceSample(uint2 pixel, float2 motionVector, MaterialInputs material)
{
    RWTexture2D<float4> baseColorOpacity = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_BASE_COLOR_OPACITY)];
    RWTexture2D<float4> normalRoughness = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_NORMAL_ROUGHNESS)];
    RWTexture2D<float4> specularAo = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_SPECULAR_AO)];
    RWTexture2D<float4> emissiveTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_EMISSIVE)];
    RWTexture2D<float2> motionVectorTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_MOTION)];
    RWTexture2D<uint2> surfaceIdentity = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_IDENTITY)];
    RWStructuredBuffer<MaterialSurfaceRecord> surfaceRecords = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORDS)];
    RWTexture2D<uint> headerTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_SLAB_HEADER)];

    const SlabMaterialBase base = MakeSlabMaterialBase(material);
    const SlabMaterialInfo slabRow = LoadSlabMaterialInfo(material.openPBRMaterialDataIndex);
#if defined(PSO_SLAB_TEMPLATE)
    const uint slabTemplate = PSO_SLAB_TEMPLATE;
#else
    const uint slabTemplate = SLAB_TEMPLATE_SINGLE;
#endif
    // A Layer program's tops are the coat and the fuzz layer (MaterialDescriptionLowering). A top with no coverage is absent,
    // never stored as a partial closure (plan P3.5). Glints are a distribution variant of the base's specular (P5b.2), any
    // template.
    const bool layered = slabTemplate == SLAB_TEMPLATE_LAYER || slabTemplate == SLAB_TEMPLATE_LAYER2;
    const bool hasCoat = layered && material.coatWeight > 0.0f;
    const bool hasFuzz = layered && material.fuzzWeight > 0.0f;
    const bool hasGlint = material.glintEnabled != 0u;
    const bool registered = slabRow.extensionKind != 0u;
    bool complexPixel = hasCoat || hasFuzz || hasGlint || registered;

    // The simple projection (closure 0 alone), today's texels bit for bit apart from Emissive.a (EON sigma, layout 7). A complex
    // pixel overwrites it with its encoding.
    float4 guideBaseColor = float4(base.diffuseAlbedo, saturate(material.opacity));
    float4 guideNormal = float4(normalize(material.normalWS), saturate(material.roughness));
    // F0 square-root encoded (BF-21): RGBA8 keeps dielectric F0 to ~1% (0.04 is exact, 51/255) where linear lost 2%.
    float4 guideSpecular = float4(sqrt(saturate(base.f0)), saturate(material.ambientOcclusion));
    float4 guideEmissive = float4(material.emissive, base.diffuseRoughness);
    uint header = MATERIALS_HEADER_SIMPLE_SLAB;

    // The wave's records: one atomic for its complex lanes, R the largest of their bounds.
    const uint bound = complexPixel ? MaterialSurfaceRecordWords(hasCoat, hasFuzz, hasGlint, registered, material.normalWS, material.coatNormalWS) : 0u;
    const uint complexLanes = WaveActiveCountBits(complexPixel);
    [branch]
    if (complexLanes > 0u)
    {
        const uint recordWords = WaveActiveMax(bound);
        const uint blockWords = MATERIALS_RECORD_BLOCK * recordWords;
        const uint waveWords = ((complexLanes + MATERIALS_RECORD_BLOCK - 1u) / MATERIALS_RECORD_BLOCK) * blockWords;
        uint waveBase = 0u;
        if (WaveIsFirstLane())
        {
            RWStructuredBuffer<uint> cursor = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORD_CURSOR)];
            InterlockedAdd(cursor[0], waveWords, waveBase);
        }
        waveBase = WaveReadLaneFirst(waveBase);
        RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORD_POOL)];
        uint poolWords;
        uint poolStride;
        pool.GetDimensions(poolWords, poolStride);
        const bool fits = waveBase + waveWords <= poolWords;
        [branch]
        if (complexPixel && fits)
        {
            const uint offset = MaterialsRecordOffset(waveBase, WavePrefixCountBits(complexPixel), recordWords);
            MaterialsTree tree = MaterialSurfaceTree(material, base, slabRow, hasCoat, hasFuzz, hasGlint);
            [branch]
            if (any(material.emissive != 0.0f))
            {
                MaterialsTreeFoldEmission(tree, MaterialsHostSurfaceView(pixel));
            }
            const MaterialsEncodedSurface encoded = MaterialsEncodeTree(tree, offset);
            guideBaseColor = encoded.baseColorOpacity;
            guideNormal = encoded.normalRoughness;
            guideSpecular = encoded.specularAo;
            guideEmissive = encoded.emissive;
            header = encoded.header;
            if (encoded.recordWords > 0u)
            {
                RWTexture2D<uint> offsetTexture = ResourceDescriptorHeap[MaterialsHostSurfaceTarget(MATERIAL_SURFACE_TARGET_RECORD_OFFSET)];
                offsetTexture[pixel] = offset;
            }
        }
        complexPixel = complexPixel && fits;
    }

    baseColorOpacity[pixel] = guideBaseColor;
    normalRoughness[pixel] = guideNormal;
    specularAo[pixel] = guideSpecular;
    emissiveTexture[pixel] = guideEmissive;
    motionVectorTexture[pixel] = motionVector;
    headerTexture[pixel] = header;

    uint width;
    uint height;
    surfaceIdentity.GetDimensions(width, height);
    const uint recordIndex = pixel.y * width + pixel.x;
    const uint coatFlag = material.coatWeight > 0.0f ? (1u << 9u) : 0u;
    const uint fuzzFlag = material.fuzzWeight > 0.0f ? (1u << 10u) : 0u;
    const uint glintFlag = hasGlint ? (1u << 12u) : 0u;
    const uint metallicWorkflow = material.metallic > 0.0f ? (1u << 8u) : 0u;
    // Every pixel material evaluation writes is a slab (P5b.3). The payloads hold nothing since layout 7: profile 0.
    const uint flags = material.surfaceFlags | coatFlag | fuzzFlag | glintFlag | metallicWorkflow | SURFACE_FLAG_SLAB;
    const uint payloadProfile = 0u;

    MaterialSurfaceRecord record = (MaterialSurfaceRecord)0;
    record.sourceObjectId = material.sourceObjectId;
    record.sourceMaterialId = material.sourceMaterialId;
    record.materialTableIndex = material.materialTableIndex;
    record.semanticFamilyAndPayload = (material.semanticFamily & 0xffffu) | ((payloadProfile & 0xffffu) << 16u);
    record.flags = flags;
    record.diagnosticReason = material.diagnosticReason;

    // One record for the lanes of a wave whose records are equal, kept at the lowest of their pixel indices. The contract
    // indexes records through identity.x, not by pixel, and a record a pixel was 32 of the 84 bytes material evaluation wrote
    // a pixel. Each pass of the loop takes the first remaining lane's record and retires the lanes that match it; waves hold
    // a few distinct records.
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
    surfaceIdentity[pixel] = uint2(
        sharedRecordIndex,
        (material.semanticFamily & 0xffu) | ((payloadProfile & 0xffu) << 8u) | ((flags & 0xffffu) << 16u));
    if (sharedRecordIndex == recordIndex)
    {
        surfaceRecords[recordIndex] = record;
    }
}

#endif // MATERIALS_MATERIAL_SURFACE_WRITE_HLSLI
