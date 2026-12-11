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

// The fragment of a deferred pixel: the guide targets of storage layout 7 (docs/material/Materials_Storage_Layout.md §2).
// BaseColorOpacity.rgb is the guide diffuse albedo, SpecularAo.rgb its square-rooted F0, NormalRoughness basis 0 (the top
// visible interface: a coat's on a coated pixel, D6) and the guide roughness, Emissive.rgb the emission folded at the view and
// Emissive.a the guide EON sigma. On a simple pixel that is its one closure; a complex pixel's closures are its record's
// (FormSurfaceLoad, formSurface.hlsli).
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
    const float4 emissive = emissiveTexture[pixelCoordinates];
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
    // Layout 7 stores no coat darkening: a stored coat is a medium closure, whose cover darkens physically (1).
    ret.coatDarkening = 1.0f;
    ret.baseDiffuseRoughness = saturate(emissive.a);
    ret.emissive = emissive.rgb;
    ret.materialFlags = record.flags;
}

// The fragment of a surface where nothing stored it, from its closure 0 (MakeSlabMaterialBase) and its own values: what
// FillFragmentInfoDirect fills from a material, and BasicRenderer's terrain from its own surface (terrainMaterial.hlsli). A
// forward PSO compiled without diffuse roughness or emission (CLOD_FORWARD_DIFFUSE_ROUGHNESS, CLOD_FORWARD_EMISSION 0) has none.
void FillFragmentInfoFromBase(inout FragmentInfo ret, in SlabMaterialBase base, in float3 normalWS, in float perceptualRoughness, in float3 emissive,
    in float opacity, in float ambientOcclusion, in float3 viewWS, in float2 pixelCoords, in uint screenSpaceAOMode, in bool transparent,
    in bool isFrontFace, in uint materialFlags)
{
    ret.materialFlags = materialFlags;
    ret.perceptualRoughnessUnclamped = perceptualRoughness;
    // Clamp the roughness to a minimum value to avoid divisions by 0 during lighting
    ret.perceptualRoughness = clamp(perceptualRoughness, MIN_PERCEPTUAL_ROUGHNESS, 1.0);
    // Remaps the roughness to a perceptually linear roughness (roughness^2)
    ret.roughness = PerceptualRoughnessToRoughness(ret.perceptualRoughness);

    ret.normalWS = normalWS;
    if (!isFrontFace && ((materialFlags & MATERIAL_DOUBLE_SIDED) != 0u)) {
        ret.normalWS = -ret.normalWS;
    }

    ret.viewWS = viewWS;
    ret.NdotV = dot(ret.normalWS, ret.viewWS);
    ret.normalWS = normalize(ret.normalWS + max(0, -ret.NdotV + MIN_N_DOT_V) * ret.viewWS);
    ret.NdotV = max(MIN_N_DOT_V, ret.NdotV);

    ret.reflectedWS = reflect(-ret.viewWS, ret.normalWS);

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
    ret.emissive = emissive;
#else
    ret.emissive = 0.0f.xxx;
#endif

    if (transparent)
    {
        ret.alpha = opacity;
        ret.diffuseAmbientOcclusion = ambientOcclusion; // Screen-space AO not applied to transparent objects
        ret.bentNormalWS = ret.normalWS;
    }
    else
    {
        ret.alpha = 1.0; // Opaque objects
        ApplyScreenSpaceAO(screenSpaceAOMode, uint2(pixelCoords), ambientOcclusion, ret.normalWS, ret.diffuseAmbientOcclusion, ret.bentNormalWS);
    }
}

// The fragment of a material's surface where nothing stored it (ray hits, forward and transparent surfaces): closure 0 from
// the material (MakeSlabMaterialBase), as material evaluation stores it.
void FillFragmentInfoDirect(inout FragmentInfo ret, in MaterialInputs materialInfo, in float3 viewWS, in float2 pixelCoords, in uint screenSpaceAOMode, in bool transparent, in bool isFrontFace, in uint materialFlags)
{
    ret.selectedMaterialMipLevel = materialInfo.selectedMaterialMipLevel;
    ret.selectedMaterialMipMaxLevel = materialInfo.selectedMaterialMipMaxLevel;
    ret.parallaxApplied = materialInfo.parallaxApplied;
    ret.geometricHeightDebug = materialInfo.geometricHeightDebug;
    FillFragmentInfoFromBase(ret, MakeSlabMaterialBase(materialInfo), materialInfo.normalWS, materialInfo.roughness, materialInfo.emissive,
        materialInfo.opacity, materialInfo.ambientOcclusion, viewWS, pixelCoords, screenSpaceAOMode, transparent, isFrontFace, materialFlags);
}

float unprojectDepth(float depth, float near, float far)
{
    return near * far / (far - depth * (far - near));
}

#endif // __UTILITY_HLSL__
