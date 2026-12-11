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
// BasicRenderer's shading helpers: screen-space AO and the FragmentInfo the lighting passes read from the stored surface. Material
// evaluation is the materials module's and is not included here: compiled programs evaluate in their own passes, and the
// terrain's surface is terrainMaterial.hlsli's (Materials_Cutover.md stage 14d).

#define FLT_MAX 3.402823466e+38f

// Perceptual roughness (what surfaces store) to the GGX alpha.
float PerceptualRoughnessToRoughness(float perceptualRoughness)
{
    return perceptualRoughness * perceptualRoughness;
}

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

float unprojectDepth(float depth, float near, float far)
{
    return near * far / (far - depth * (far - near));
}

#endif // __UTILITY_HLSL__
