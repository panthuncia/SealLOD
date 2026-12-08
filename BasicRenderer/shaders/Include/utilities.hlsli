#ifndef __UTILITY_HLSL__
#define __UTILITY_HLSL__
#include "include/structs.hlsli"
#include "include/cbuffers.hlsli"
#include "Common/defines.h"
#include "include/vertex.hlsli"
#include "include/materialFlags.hlsli"
#include "include/materialBindingSpan.hlsli"
#include "include/parallax.hlsli"
#include "include/gammaCorrection.hlsli"
#include "include/constants.hlsli"
#include "include/dynamicSwizzle.hlsli"
#include "include/materialTextureBinding.hlsli"
#include "include/outputTypes.hlsli"
#include "include/waveIntrinsicsHelpers.hlsli"
// Material input evaluation and closure 0 are the materials module's (materialInputs.hlsli, materialSurface.hlsli, which
// also bring the slab storage decode). What stays here is BasicRenderer's: the forward-transparent UV fetch, screen-space
// AO, and the FragmentInfo the lighting passes read.
#include "MaterialsShaders/include/materialSurface.hlsli"

#define FLT_MAX 3.402823466e+38f
float3 SignedOctEncode(float3 n)
{
    float3 OutN;

    n /= (abs(n.x) + abs(n.y) + abs(n.z));

    OutN.y = n.y * 0.5 + 0.5;
    OutN.x = n.x * 0.5 + OutN.y;
    OutN.y = n.x * -0.5 + OutN.y;

    OutN.z = saturate(n.z * FLT_MAX);
    return OutN;
}

float3 SignedOctDecode(float3 n)
{
    float3 OutN;

    OutN.x = (n.x - n.y);
    OutN.y = (n.x + n.y) - 1.0;
    OutN.z = n.z * 2.0 - 1.0;
    OutN.z = OutN.z * (1.0 - abs(OutN.x) - abs(OutN.y));
 
    OutN = normalize(OutN);
    return OutN;
}

void AppendOpenPBRForwardUvSamples(
    inout MaterialUvCache cache,
    in VisBufferPSInput input,
    in OpenPBRMaterialInfo openPBRMaterialInfo);

#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
void BuildForwardTransparentMaterialUvData(
    in VisBufferPSInput input,
    in MaterialInfo materialInfo,
    uint materialFlags,
    out MaterialUvCache cache,
    out MaterialUvBindings bindings)
{
    cache = (MaterialUvCache)0;
    InitializeMaterialUvBindings(bindings);

#if CLOD_FORWARD_UV_SET_COUNT == 0
    return;
#else

    uint cacheIndexByUvSet[MATERIAL_MAX_UNIQUE_UV_SETS];

    [unroll]
    for (uint uvSetIndex = 0u; uvSetIndex < MATERIAL_MAX_UNIQUE_UV_SETS; ++uvSetIndex)
    {
        cacheIndexByUvSet[uvSetIndex] = MATERIAL_INVALID_UV_CACHE_INDEX;
    }

#if CLOD_FORWARD_UV_SET_COUNT > 0
    const float4 uvSet01 = input.uvSet01;
    const float4 uvSet01Dx = ddx(uvSet01);
    const float4 uvSet01Dy = ddy(uvSet01);
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 2
    const float4 uvSet23 = input.uvSet23;
    const float4 uvSet23Dx = ddx(uvSet23);
    const float4 uvSet23Dy = ddy(uvSet23);
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 4
    const float4 uvSet45 = input.uvSet45;
    const float4 uvSet45Dx = ddx(uvSet45);
    const float4 uvSet45Dy = ddy(uvSet45);
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 6
    const float4 uvSet67 = input.uvSet67;
    const float4 uvSet67Dx = ddx(uvSet67);
    const float4 uvSet67Dy = ddy(uvSet67);
#endif

    [unroll]
    for (uint slot = 0u; slot < MATERIAL_TEXTURE_SLOT_COUNT; ++slot)
    {
        const MaterialTextureSlot textureSlot = (MaterialTextureSlot)slot;
        if (!MaterialSlotEnabled(materialInfo, materialFlags, textureSlot))
        {
            continue;
        }

        const uint uvSetIndex = MaterialSlotUvSetIndex(materialInfo, textureSlot);
        if (uvSetIndex >= CLOD_FORWARD_UV_SET_COUNT || cacheIndexByUvSet[uvSetIndex] != MATERIAL_INVALID_UV_CACHE_INDEX)
        {
            continue;
        }

        const uint cacheIndex = cache.count;
        MaterialUvSample sample = (MaterialUvSample)0;
        sample.uvSetIndex = uvSetIndex;

        switch (uvSetIndex)
        {
#if CLOD_FORWARD_UV_SET_COUNT > 0
        case 0u:
            sample.uv = uvSet01.xy;
            sample.dUVdx = uvSet01Dx.xy;
            sample.dUVdy = uvSet01Dy.xy;
            break;
        case 1u:
            sample.uv = uvSet01.zw;
            sample.dUVdx = uvSet01Dx.zw;
            sample.dUVdy = uvSet01Dy.zw;
            break;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 2
        case 2u:
            sample.uv = uvSet23.xy;
            sample.dUVdx = uvSet23Dx.xy;
            sample.dUVdy = uvSet23Dy.xy;
            break;
        case 3u:
            sample.uv = uvSet23.zw;
            sample.dUVdx = uvSet23Dx.zw;
            sample.dUVdy = uvSet23Dy.zw;
            break;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 4
        case 4u:
            sample.uv = uvSet45.xy;
            sample.dUVdx = uvSet45Dx.xy;
            sample.dUVdy = uvSet45Dy.xy;
            break;
        case 5u:
            sample.uv = uvSet45.zw;
            sample.dUVdx = uvSet45Dx.zw;
            sample.dUVdy = uvSet45Dy.zw;
            break;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 6
        case 6u:
            sample.uv = uvSet67.xy;
            sample.dUVdx = uvSet67Dx.xy;
            sample.dUVdy = uvSet67Dy.xy;
            break;
        case 7u:
            sample.uv = uvSet67.zw;
            sample.dUVdx = uvSet67Dx.zw;
            sample.dUVdy = uvSet67Dy.zw;
            break;
#endif
        default:
            break;
        }

        cache.samples[cacheIndex] = sample;
        cacheIndexByUvSet[uvSetIndex] = cacheIndex;
        cache.count = cacheIndex + 1u;
    }

    // A glint reads UV set 0 where the base colour binds none (GetGlintUvSample): it needs no texture.
    if (materialInfo.glintEnabled != 0u && cacheIndexByUvSet[0u] == MATERIAL_INVALID_UV_CACHE_INDEX &&
        cache.count < MATERIAL_MAX_UNIQUE_UV_SETS)
    {
        MaterialUvSample sample = (MaterialUvSample)0;
        sample.uvSetIndex = 0u;
        sample.uv = uvSet01.xy;
        sample.dUVdx = uvSet01Dx.xy;
        sample.dUVdy = uvSet01Dy.xy;
        cache.samples[cache.count] = sample;
        cacheIndexByUvSet[0u] = cache.count;
        cache.count += 1u;
    }

#if defined(PSO_OPENPBR_COAT_TEXTURES) || defined(PSO_OPENPBR_FUZZ_TEXTURES)
    AppendOpenPBRForwardUvSamples(cache, input, LoadOpenPBRMaterialInfo(materialInfo));
#endif

    [unroll]
    for (uint cacheIndex = 0u; cacheIndex < MATERIAL_MAX_UNIQUE_UV_SETS; ++cacheIndex)
    {
        if (cacheIndex >= cache.count)
        {
            break;
        }

        const uint uvSetIndex = cache.samples[cacheIndex].uvSetIndex;
        if (uvSetIndex < MATERIAL_MAX_UNIQUE_UV_SETS)
        {
            cacheIndexByUvSet[uvSetIndex] = cacheIndex;
        }
    }

    const uint uv0CacheIndex = cacheIndexByUvSet[0u];

    [unroll]
    for (uint slot = 0u; slot < MATERIAL_TEXTURE_SLOT_COUNT; ++slot)
    {
        const MaterialTextureSlot textureSlot = (MaterialTextureSlot)slot;
        if (!MaterialSlotEnabled(materialInfo, materialFlags, textureSlot))
        {
            continue;
        }

        uint cacheIndex = MATERIAL_INVALID_UV_CACHE_INDEX;
        const uint uvSetIndex = MaterialSlotUvSetIndex(materialInfo, textureSlot);
        if (uvSetIndex < MATERIAL_MAX_UNIQUE_UV_SETS)
        {
            cacheIndex = cacheIndexByUvSet[uvSetIndex];
        }
        if (cacheIndex == MATERIAL_INVALID_UV_CACHE_INDEX)
        {
            cacheIndex = uv0CacheIndex;
        }

        bindings.cacheIndexBySlot[slot] = cacheIndex;
    }

#if defined(PSO_OPENPBR_COAT_TEXTURES) || defined(PSO_OPENPBR_FUZZ_TEXTURES)
    const OpenPBRMaterialInfo openPBRMaterialInfo = LoadOpenPBRMaterialInfo(materialInfo);
#endif

#if defined(PSO_OPENPBR_COAT_TEXTURES)
    const uint openPBRCoatUvSetIndices[3] = {
        openPBRMaterialInfo.coatColorUvSetIndex,
        openPBRMaterialInfo.coatWeightUvSetIndex,
        openPBRMaterialInfo.coatRoughnessUvSetIndex
    };
    const uint openPBRCoatTextureIndices[3] = {
        openPBRMaterialInfo.coatColorTextureIndex,
        openPBRMaterialInfo.coatWeightTextureIndex,
        openPBRMaterialInfo.coatRoughnessTextureIndex
    };
    const uint openPBRCoatSamplerIndices[3] = {
        openPBRMaterialInfo.coatColorSamplerIndex,
        openPBRMaterialInfo.coatWeightSamplerIndex,
        openPBRMaterialInfo.coatRoughnessSamplerIndex
    };

    [unroll]
    for (uint coatSlot = 0u; coatSlot < 3u; ++coatSlot)
    {
        if (!HasOpenPBRTexture(openPBRCoatTextureIndices[coatSlot], openPBRCoatSamplerIndices[coatSlot]))
        {
            continue;
        }

        uint cacheIndex = MATERIAL_INVALID_UV_CACHE_INDEX;
        const uint uvSetIndex = openPBRCoatUvSetIndices[coatSlot];
        if (uvSetIndex < MATERIAL_MAX_UNIQUE_UV_SETS)
        {
            cacheIndex = cacheIndexByUvSet[uvSetIndex];
        }
        if (cacheIndex == MATERIAL_INVALID_UV_CACHE_INDEX)
        {
            cacheIndex = uv0CacheIndex;
        }

        bindings.openPBRCacheIndexBySlot[coatSlot] = cacheIndex;
    }
#endif

#if defined(PSO_OPENPBR_FUZZ_TEXTURES)
    const uint openPBRFuzzUvSetIndices[3] = {
        openPBRMaterialInfo.fuzzColorUvSetIndex,
        openPBRMaterialInfo.fuzzWeightUvSetIndex,
        openPBRMaterialInfo.fuzzRoughnessUvSetIndex
    };
    const uint openPBRFuzzTextureIndices[3] = {
        openPBRMaterialInfo.fuzzColorTextureIndex,
        openPBRMaterialInfo.fuzzWeightTextureIndex,
        openPBRMaterialInfo.fuzzRoughnessTextureIndex
    };
    const uint openPBRFuzzSamplerIndices[3] = {
        openPBRMaterialInfo.fuzzColorSamplerIndex,
        openPBRMaterialInfo.fuzzWeightSamplerIndex,
        openPBRMaterialInfo.fuzzRoughnessSamplerIndex
    };

    [unroll]
    for (uint fuzzSlot = 0u; fuzzSlot < 3u; ++fuzzSlot)
    {
        if (!HasOpenPBRTexture(openPBRFuzzTextureIndices[fuzzSlot], openPBRFuzzSamplerIndices[fuzzSlot]))
        {
            continue;
        }

        uint cacheIndex = MATERIAL_INVALID_UV_CACHE_INDEX;
        const uint uvSetIndex = openPBRFuzzUvSetIndices[fuzzSlot];
        if (uvSetIndex < MATERIAL_MAX_UNIQUE_UV_SETS)
        {
            cacheIndex = cacheIndexByUvSet[uvSetIndex];
        }
        if (cacheIndex == MATERIAL_INVALID_UV_CACHE_INDEX)
        {
            cacheIndex = uv0CacheIndex;
        }

        bindings.openPBRCacheIndexBySlot[fuzzSlot + 3u] = cacheIndex;
    }
#endif

    if ((materialFlags & MATERIAL_NORMAL_MAP) != 0u)
    {
        bindings.tbnCacheIndex = bindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_NORMAL];
        bindings.hasTbnSource = bindings.tbnCacheIndex != MATERIAL_INVALID_UV_CACHE_INDEX;
    }
    else if ((materialFlags & MATERIAL_PARALLAX) != 0u)
    {
        bindings.tbnCacheIndex = bindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_HEIGHT];
        bindings.hasTbnSource = bindings.tbnCacheIndex != MATERIAL_INVALID_UV_CACHE_INDEX;
    }

    if ((materialFlags & (MATERIAL_PARALLAX | MATERIAL_GEOMETRIC_DISPLACEMENT)) != 0u)
    {
        bindings.heightCacheIndex = bindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_HEIGHT];
        bindings.hasHeightSource = bindings.heightCacheIndex != MATERIAL_INVALID_UV_CACHE_INDEX;
    }
    ApplyMaterialUvTransformToCache(cache, materialInfo);
#endif
}

float2 GetForwardTransparentUvSet(in VisBufferPSInput input, uint uvSetIndex)
{
    switch (uvSetIndex)
    {
#if CLOD_FORWARD_UV_SET_COUNT > 0
    case 0u:
        return input.uvSet01.xy;
    case 1u:
        return input.uvSet01.zw;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 2
    case 2u:
        return input.uvSet23.xy;
    case 3u:
        return input.uvSet23.zw;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 4
    case 4u:
        return input.uvSet45.xy;
    case 5u:
        return input.uvSet45.zw;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 6
    case 6u:
        return input.uvSet67.xy;
    case 7u:
        return input.uvSet67.zw;
#endif
    default:
        return float2(0.0f, 0.0f);
    }
}

void AppendForwardMaterialUvSample(inout MaterialUvCache cache, uint uvSetIndex, in VisBufferPSInput input)
{
    if (cache.count >= MATERIAL_MAX_UNIQUE_UV_SETS)
    {
        return;
    }

    const float2 uv = GetForwardTransparentUvSet(input, uvSetIndex);

    MaterialUvSample sample = (MaterialUvSample)0;
    sample.uvSetIndex = uvSetIndex;
    sample.uv = uv;
    sample.dUVdx = ddx(uv);
    sample.dUVdy = ddy(uv);
    cache.samples[cache.count] = sample;
    cache.count++;
}

void AppendOpenPBRForwardUvSamples(
    inout MaterialUvCache cache,
    in VisBufferPSInput input,
    in OpenPBRMaterialInfo openPBRMaterialInfo)
{
#if defined(PSO_OPENPBR_COAT_TEXTURES)
    const uint coatUvSetIndices[3] = {
        openPBRMaterialInfo.coatColorUvSetIndex,
        openPBRMaterialInfo.coatWeightUvSetIndex,
        openPBRMaterialInfo.coatRoughnessUvSetIndex
    };
    const uint coatTextureIndices[3] = {
        openPBRMaterialInfo.coatColorTextureIndex,
        openPBRMaterialInfo.coatWeightTextureIndex,
        openPBRMaterialInfo.coatRoughnessTextureIndex
    };
    const uint coatSamplerIndices[3] = {
        openPBRMaterialInfo.coatColorSamplerIndex,
        openPBRMaterialInfo.coatWeightSamplerIndex,
        openPBRMaterialInfo.coatRoughnessSamplerIndex
    };

    [unroll]
    for (uint coatSlot = 0u; coatSlot < 3u; ++coatSlot)
    {
        if (!HasOpenPBRTexture(coatTextureIndices[coatSlot], coatSamplerIndices[coatSlot]))
        {
            continue;
        }

        const uint uvSetIndex = coatUvSetIndices[coatSlot];
        if (FindMaterialUvCacheIndex(cache, uvSetIndex) != MATERIAL_INVALID_UV_CACHE_INDEX)
        {
            continue;
        }

        AppendForwardMaterialUvSample(cache, uvSetIndex, input);
    }
#endif

#if defined(PSO_OPENPBR_FUZZ_TEXTURES)
    const uint fuzzUvSetIndices[3] = {
        openPBRMaterialInfo.fuzzColorUvSetIndex,
        openPBRMaterialInfo.fuzzWeightUvSetIndex,
        openPBRMaterialInfo.fuzzRoughnessUvSetIndex
    };
    const uint fuzzTextureIndices[3] = {
        openPBRMaterialInfo.fuzzColorTextureIndex,
        openPBRMaterialInfo.fuzzWeightTextureIndex,
        openPBRMaterialInfo.fuzzRoughnessTextureIndex
    };
    const uint fuzzSamplerIndices[3] = {
        openPBRMaterialInfo.fuzzColorSamplerIndex,
        openPBRMaterialInfo.fuzzWeightSamplerIndex,
        openPBRMaterialInfo.fuzzRoughnessSamplerIndex
    };

    [unroll]
    for (uint fuzzSlot = 0u; fuzzSlot < 3u; ++fuzzSlot)
    {
        if (!HasOpenPBRTexture(fuzzTextureIndices[fuzzSlot], fuzzSamplerIndices[fuzzSlot]))
        {
            continue;
        }

        const uint uvSetIndex = fuzzUvSetIndices[fuzzSlot];
        if (FindMaterialUvCacheIndex(cache, uvSetIndex) != MATERIAL_INVALID_UV_CACHE_INDEX)
        {
            continue;
        }

        AppendForwardMaterialUvSample(cache, uvSetIndex, input);
    }
#endif
}

MaterialUvCache BuildMaterialUvCacheFromForwardInput(
    in VisBufferPSInput input,
    in MaterialInfo materialInfo,
    uint materialFlags)
{
    MaterialUvCache cache = (MaterialUvCache)0;

    [unroll]
    for (uint slot = 0u; slot < MATERIAL_TEXTURE_SLOT_COUNT; ++slot)
    {
        const MaterialTextureSlot textureSlot = (MaterialTextureSlot)slot;
        if (!MaterialSlotEnabled(materialInfo, materialFlags, textureSlot))
        {
            continue;
        }

        const uint uvSetIndex = MaterialSlotUvSetIndex(materialInfo, textureSlot);
        if (FindMaterialUvCacheIndex(cache, uvSetIndex) != MATERIAL_INVALID_UV_CACHE_INDEX)
        {
            continue;
        }

        AppendForwardMaterialUvSample(cache, uvSetIndex, input);
    }

    // A glint reads UV set 0 where the base colour binds none (GetGlintUvSample): it needs no texture.
    if (materialInfo.glintEnabled != 0u && FindMaterialUvCacheIndex(cache, 0u) == MATERIAL_INVALID_UV_CACHE_INDEX)
    {
        AppendForwardMaterialUvSample(cache, 0u, input);
    }

#if defined(PSO_OPENPBR_COAT_TEXTURES) || defined(PSO_OPENPBR_FUZZ_TEXTURES)
    AppendOpenPBRForwardUvSamples(cache, input, LoadOpenPBRMaterialInfo(materialInfo));
#endif

    ApplyMaterialUvTransformToCache(cache, materialInfo);
    return cache;
}
#endif

// Screen-space ambient occlusion at a pixel (screenSpaceAOMode is SCREEN_SPACE_AO_MODE_*, GetRootScreenSpaceAOMode() in
// lighting passes): the diffuse occlusion is the smaller of the material's and the screen-space visibility, and the bent
// normal is CORTAO's where it ran, the shading normal otherwise.
void ApplyScreenSpaceAO(uint screenSpaceAOMode, uint2 pixel, float materialAO, float3 normalWS, out float diffuseAO, out float3 bentNormalWS)
{
    diffuseAO = materialAO;
    bentNormalWS = normalWS;
    if (screenSpaceAOMode == SCREEN_SPACE_AO_MODE_XEGTAO)
    {
        Texture2D<uint> aoTexture = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Builtin::GTAO::OutputAOTerm)];
        diffuseAO = min(materialAO, float(aoTexture[pixel].x) / 255.0f);
    }
    else if (screenSpaceAOMode == SCREEN_SPACE_AO_MODE_CORTAO)
    {
        Texture2D<float4> aoTexture = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Cortao::OutputAO)];
        const float4 ao = aoTexture[pixel];
        diffuseAO = min(materialAO, ao.a);
        // Zero where the filter cancelled the bent normal out.
        if (dot(ao.xyz, ao.xyz) > 0.25f)
        {
            bentNormalWS = normalize(ao.xyz);
        }
    }
}

// The fragment of a deferred pixel: closure 0 as material evaluation stored it (BaseColorOpacity.rgb is its diffuse albedo,
// SpecularAo.rgb its square-rooted F0, NormalRoughness its normal and roughness, or Payload1's under a cover: layout 2, D6), the EON sigma
// from the material's OpenPBR row (not stored), the emission. The closures beyond it are LoadSlabLightingSurface's.
void GetFragmentInfoCanonicalSurface(in uint2 pixelCoordinates, in float3 viewWS, in float3 fragPosViewSpace, in float3 fragPosWorldSpace, in uint screenSpaceAOMode, out FragmentInfo ret) {
    ret = (FragmentInfo)0;
    ret.pixelCoords = pixelCoordinates;
    ret.fragPosViewSpace = fragPosViewSpace;
    ret.fragPosWorldSpace = fragPosWorldSpace;
    ret.selectedMaterialMipLevel = MATERIAL_DEBUG_INVALID_MIP_LEVEL;
    ret.selectedMaterialMipMaxLevel = 0u;
    ret.parallaxApplied = 0u;

    Texture2D<float4> baseColorOpacityTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity)];
    Texture2D<float4> normalRoughnessTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
    Texture2D<float4> specularAoTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SpecularAo)];
    Texture2D<float4> emissiveTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Emissive)];
    Texture2D<uint2> identityTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Identity)];
    StructuredBuffer<SARPSurfaceRecordV1> records = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Records)];

    const float4 baseColorOpacity = baseColorOpacityTexture[pixelCoordinates];
    float4 normalRoughness = normalRoughnessTexture[pixelCoordinates];
    const float4 specularAo = specularAoTexture[pixelCoordinates];
    const uint2 identity = identityTexture[pixelCoordinates];
    // Layout 2 (D6): under a cover NormalRoughness is the cover's; closure 0's normal and roughness are in Payload1.
    Texture2D<uint> slabHeaderTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    if (SlabHeaderHasCoat(SlabDecodeHeader(slabHeaderTexture[pixelCoordinates])))
    {
        Texture2D<float4> payload0Texture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Payload0)];
        Texture2D<float4> payload1Texture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Payload1)];
        const SlabStoredCover cover = SlabDecodeCover(normalRoughness, payload0Texture[pixelCoordinates], payload1Texture[pixelCoordinates]);
        normalRoughness = float4(cover.baseNormal, cover.baseRoughness);
    }
    uint surfaceRecordCount;
    uint surfaceRecordStride;
    records.GetDimensions(surfaceRecordCount, surfaceRecordStride);
    SARPSurfaceRecordV1 record = (SARPSurfaceRecordV1)0;
    if (identity.x < surfaceRecordCount) {
        record = records[identity.x];
    }

    ret.normalWS = normalize(normalRoughness.xyz);
    ret.perceptualRoughnessUnclamped = normalRoughness.w;
    ret.perceptualRoughness = clamp(normalRoughness.w, MIN_PERCEPTUAL_ROUGHNESS, 1.0f);
    ret.roughness = PerceptualRoughnessToRoughness(ret.perceptualRoughness);
    ret.viewWS = viewWS;
    ret.NdotV = dot(ret.normalWS, ret.viewWS);
    ret.normalWS = normalize(ret.normalWS + max(0.0f, -ret.NdotV + MIN_N_DOT_V) * ret.viewWS);
    ret.NdotV = max(MIN_N_DOT_V, dot(ret.normalWS, ret.viewWS));
    ret.reflectedWS = reflect(-ret.viewWS, ret.normalWS);
    ret.alpha = baseColorOpacity.a;

    ApplyScreenSpaceAO(screenSpaceAOMode, pixelCoordinates, specularAo.a, ret.normalWS, ret.diffuseAmbientOcclusion, ret.bentNormalWS);

    ret.diffuseColor = baseColorOpacity.rgb;
    ret.F0 = specularAo.rgb * specularAo.rgb; // stored square-root encoded (BF-21)
    ret.coatDarkening = 1.0f;
    if (identity.x < surfaceRecordCount) {
        const OpenPBRMaterialInfo row = LoadOpenPBRMaterialInfo(record.materialTableIndex);
        ret.baseDiffuseRoughness = saturate(row.baseDiffuseRoughness);
        ret.coatDarkening = saturate(row.coatDarkening); // per material: the stored cover has no room for it
    } else {
        ret.baseDiffuseRoughness = saturate(LoadOpenPBRMaterialInfo(record.materialTableIndex).baseDiffuseRoughness);
    }
    ret.emissive = emissiveTexture[pixelCoordinates].rgb;
    ret.materialFlags = record.flags;
}

// The fragment of a material's surface where nothing stored it (ray hits, forward and transparent surfaces): closure 0 from
// the material (MakeSlabMaterialBase), as material evaluation stores it. A forward PSO compiled without diffuse roughness
// or emission (CLOD_FORWARD_DIFFUSE_ROUGHNESS, CLOD_FORWARD_EMISSION 0) has none.
void FillFragmentInfoDirect(inout FragmentInfo ret, in MaterialInputs materialInfo, in float3 viewWS, in float2 pixelCoords, in uint screenSpaceAOMode, in bool transparent, in bool isFrontFace, in uint materialFlags)
{
    ret.materialFlags = materialFlags;
    ret.selectedMaterialMipLevel = materialInfo.selectedMaterialMipLevel;
    ret.selectedMaterialMipMaxLevel = materialInfo.selectedMaterialMipMaxLevel;
    ret.parallaxApplied = materialInfo.parallaxApplied;
    ret.geometricHeightDebug = materialInfo.geometricHeightDebug;
    float perceptualRoughness = materialInfo.roughness;
    ret.perceptualRoughnessUnclamped = perceptualRoughness;
    // Clamp the roughness to a minimum value to avoid divisions by 0 during lighting
    ret.perceptualRoughness = clamp(perceptualRoughness, MIN_PERCEPTUAL_ROUGHNESS, 1.0);
    // Remaps the roughness to a perceptually linear roughness (roughness^2)
    ret.roughness = PerceptualRoughnessToRoughness(ret.perceptualRoughness);

    ret.normalWS = materialInfo.normalWS;
    if (!isFrontFace && ((materialFlags & MATERIAL_DOUBLE_SIDED) != 0u)) {
        ret.normalWS = -ret.normalWS;
    }

    ret.viewWS = viewWS;
    ret.NdotV = dot(ret.normalWS, ret.viewWS);
    ret.normalWS = normalize(ret.normalWS + max(0, -ret.NdotV + MIN_N_DOT_V) * ret.viewWS);
    ret.NdotV = max(MIN_N_DOT_V, ret.NdotV);

    ret.reflectedWS = reflect(-ret.viewWS, ret.normalWS);

    const SlabMaterialBase base = MakeSlabMaterialBase(materialInfo);
    ret.diffuseColor = base.diffuseAlbedo;
    ret.F0 = base.f0;
#if !defined(CLOD_FORWARD_DIFFUSE_ROUGHNESS) || CLOD_FORWARD_DIFFUSE_ROUGHNESS
    ret.baseDiffuseRoughness = base.diffuseRoughness;
#else
    ret.baseDiffuseRoughness = 0.0f;
#endif
    ret.coatF0 = base.coatF0;
    ret.coatDarkening = base.coatDarkening;
#if !defined(CLOD_FORWARD_EMISSION) || CLOD_FORWARD_EMISSION
    ret.emissive = materialInfo.emissive;
#else
    ret.emissive = 0.0f.xxx;
#endif

    if (transparent)
    {
        ret.alpha = materialInfo.opacity;
        ret.diffuseAmbientOcclusion = materialInfo.ambientOcclusion; // Screen-space AO not applied to transparent objects
        ret.bentNormalWS = ret.normalWS;
    }
    else
    {
        ret.alpha = 1.0; // Opaque objects
        ApplyScreenSpaceAO(screenSpaceAOMode, uint2(pixelCoords), materialInfo.ambientOcclusion, ret.normalWS, ret.diffuseAmbientOcclusion, ret.bentNormalWS);
    }
}

float unprojectDepth(float depth, float near, float far)
{
    return near * far / (far - depth * (far - near));
}

#endif // __UTILITY_HLSL__
