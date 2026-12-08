#ifndef MATERIALS_MATERIAL_INPUTS_HLSLI
#define MATERIALS_MATERIAL_INPUTS_HLSLI

// The materials module's material input evaluation (Materials_Module_Plan.md stage 7): MaterialInputs, a material's rows
// (OpenPBR and slab), its texture and UV sampling, parallax, and object-surface and triplanar sampling. The evaluation at a
// geometry sample is MaterialEvaluateAtGeometry (materials.geometry.v1); the surface built from the inputs is
// materialSurface.hlsli's.
//
// Besides the three interfaces below (textures, debug, geometry), the host implements MaterialsHost/materials_inputs.hlsli:
// the row and frame reads material evaluation makes, and the row types (OpenPBRMaterialInfo, SlabMaterialInfo, MaterialInfo,
// MaterialEvalInfo), material flags, binding spans and UV transforms that the host's material table publishes.
//
//   OpenPBRMaterialInfo MaterialsHostLoadOpenPBRRow(uint row)   a material's OpenPBR row
//   SlabMaterialInfo MaterialsHostLoadSlabRow(uint slot)         a material slot's slab instance row
//   MaterialsHostFrame MaterialsHostLoadFrame()                  the frame's camera position and parallax settings

#include "MaterialsHost/materials_inputs.hlsli"
#include "MaterialsShaders/include/materialTextures.hlsli"
#include "MaterialsShaders/include/materialDebug.hlsli"
#include "MaterialsShaders/include/materialGeometry.hlsli"

struct MaterialInputs
{
    float3 albedo;
    float3 normalWS;
    float3 emissive;
    float3 coatColor;
    float metallic;
    float roughness;
    float coatWeight;
    float coatRoughness;
    // The coat's normal: the unperturbed geometric normal, which the base's normal map does not bend (KHR_materials_clearcoat
    // without clearcoatNormalTexture; OpenPBR/standard_surface geometry_coat_normal defaults to Nworld). Paths without a
    // geometric normal at hand use normalWS.
    float3 coatNormalWS;
    float3 fuzzColor;
    float fuzzWeight;
    float fuzzRoughness;
    float opacity;
    float ambientOcclusion;
    uint openPBRMaterialDataIndex;
    uint selectedMaterialMipLevel;
    uint selectedMaterialMipMaxLevel;
    uint parallaxApplied;
    uint terrainRvtDebugFlags;
    uint terrainRvtRequestedMip;
    uint terrainRvtResidentMip;
    uint terrainRvtPageTableIndex;
    uint terrainRvtPhysicalPageIndex;
    uint terrainRvtAtlasPoolIndex;
    uint terrainRvtOwnerPageTableIndex;
    uint terrainRvtFallbackReason;
    uint2 terrainRvtPageCoord;
    float2 terrainRvtPageUv;
    float3 terrainRvtAtlasUv;
    float2 terrainRvtPhysicalTileUv;
    float3 terrainRvtSampleAlbedo;
    float3 terrainRvtSampleAlbedoPoint;
    float3 terrainRvtSampleNormal;
    float3 terrainRvtSampleMaterial;
    float terrainRvtHeightScale;
    float2 terrainRvtLocal;
    uint terrainRvtTerrainClipCount;
    float geometricHeightDebug;
    // Glints (slabGlint.hlsli): MaterialGlint packed as (density, microRoughness, filterWidth, 0), and the UV the glint
    // lattice lies in with its screen-space gradients (the base colour's UV sample, or a ray cone's footprint).
    uint glintEnabled;
    float4 glintParameters;
    float2 glintUv;
    float2 glintDUVdx;
    float2 glintDUVdy;
    uint2 sourceObjectId;
    uint2 sourceMaterialId;
    uint materialTableIndex;
    uint semanticFamily;
    uint surfaceFlags;
    uint diagnosticReason;
};

#if defined(PSO_OPENPBR_COAT_COLOR_TEXTURE) || defined(PSO_OPENPBR_COAT_WEIGHT_TEXTURE) || defined(PSO_OPENPBR_COAT_ROUGHNESS_TEXTURE)
#define PSO_OPENPBR_COAT_TEXTURES 1
#endif

#if defined(PSO_OPENPBR_FUZZ_COLOR_TEXTURE) || defined(PSO_OPENPBR_FUZZ_WEIGHT_TEXTURE) || defined(PSO_OPENPBR_FUZZ_ROUGHNESS_TEXTURE)
#define PSO_OPENPBR_FUZZ_TEXTURES 1
#endif


struct OpenPBRSurfaceSample
{
    uint openPBRMaterialDataIndex;
    float3 baseColor;
    float baseMetalness;
    float specularRoughness;
    float3 coatColor;
    float coatWeight;
    float coatRoughness;
    float3 fuzzColor;
    float fuzzWeight;
    float fuzzRoughness;
    float opacity;
    float3 emissive;
};

// A surface written through materials.surface.write names no material row (surfaceContributor.hlsli): OpenPBR's defaults
// (OpenPBRMaterialParameters in MaterialDescription.h) stand in for it.
OpenPBRMaterialInfo DefaultOpenPBRMaterialInfo()
{
    OpenPBRMaterialInfo info = (OpenPBRMaterialInfo)0;
    info.baseWeight = 1.0f;
    info.baseColor = 0.8f.xxx;
    info.subsurfaceColor = 0.8f.xxx;
    info.subsurfaceRadius = 1.0f;
    info.subsurfaceRadiusScale = float3(1.0f, 0.5f, 0.25f);
    info.specularWeight = 1.0f;
    info.specularColor = 1.0f.xxx;
    info.specularRoughness = 0.3f;
    info.specularIor = 1.5f;
    info.specularAnisotropyRotationCosSin = float2(1.0f, 0.0f);
    info.coatColor = 1.0f.xxx;
    info.coatIor = 1.6f;
    info.coatDarkening = 1.0f;
    info.coatAnisotropyRotationCosSin = float2(1.0f, 0.0f);
    info.fuzzColor = 1.0f.xxx;
    info.fuzzRoughness = 0.5f;
    info.transmissionColor = 1.0f.xxx;
    info.transmissionDispersionAbbeNumber = 20.0f;
    info.thinFilmThickness = 0.5f;
    info.thinFilmIor = 1.4f;
    info.emissionColor = 1.0f.xxx;
    info.geometryOpacity = 1.0f;
    return info;
}

OpenPBRMaterialInfo LoadOpenPBRMaterialInfo(uint openPBRMaterialDataIndex)
{
    if (openPBRMaterialDataIndex == 0xFFFFFFFFu)
    {
        return DefaultOpenPBRMaterialInfo();
    }
    OpenPBRMaterialInfo info = MaterialsHostLoadOpenPBRRow(openPBRMaterialDataIndex);
#if defined(MATERIAL_EVAL_BINDING_SPANS)
    // Material evaluation takes the coat/fuzz textures from the slot's binding span (P3.3). The slab row shares the slot.
    ApplyMaterialBindingSpan(MaterialsHostLoadSlabRow(openPBRMaterialDataIndex), info);
#endif
    return info;
}

// The slab instance row of a material slot (the same index as its OpenPBR row).
SlabMaterialInfo LoadSlabMaterialInfo(uint materialSlot)
{
    return MaterialsHostLoadSlabRow(materialSlot);
}

OpenPBRMaterialInfo LoadOpenPBRMaterialInfo(MaterialInfo materialInfo)
{
    return LoadOpenPBRMaterialInfo(materialInfo.openPBRMaterialDataIndex);
}

OpenPBRMaterialInfo LoadOpenPBRMaterialInfo(MaterialEvalInfo materialInfo)
{
    return LoadOpenPBRMaterialInfo(materialInfo.openPBRMaterialDataIndex);
}



float3 DecodeMaterialNormalSample(float4 textureNormal, uint3 channels, uint materialFlags)
{
    float3 tangentSpaceNormal;
    if (channels.z >= 4u)
    {
        float2 xy = float2(
            DynamicSwizzle(textureNormal, channels.x),
            DynamicSwizzle(textureNormal, channels.y)) * 2.0f - 1.0f;
        tangentSpaceNormal = float3(xy, sqrt(saturate(1.0f - dot(xy, xy))));
    }
    else
    {
        tangentSpaceNormal = DynamicSwizzle(textureNormal, channels) * 2.0f - 1.0f;
    }

    tangentSpaceNormal = normalize(tangentSpaceNormal);
    if ((materialFlags & MATERIAL_NEGATE_NORMALS) != 0u) tangentSpaceNormal = -tangentSpaceNormal;
    if ((materialFlags & MATERIAL_INVERT_NORMAL_GREEN) != 0u) tangentSpaceNormal.g = -tangentSpaceNormal.g;
    return tangentSpaceNormal;
}

// log2 of the UV one pixel covers along the derivatives' longer axis: the mip trilinear filtering selects, for a texture
// one texel wide. TextureStreamingPolicy.h's TopForFootprint adds log2 of the texture's largest side.
float MaterialStreamingFootprintLog2(float2 dUVdx, float2 dUVdy)
{
    const float majorSq = max(dot(dUVdx, dUVdx), dot(dUVdy, dUVdy));
    return 0.5f * log2(max(majorSq, 1.0e-16f));
}


OpenPBRSurfaceSample ResolveCanonicalOpenPBRSurface(
    MaterialInfo materialInfo,
    OpenPBRMaterialInfo openPBRMaterialInfo,
    float3 sampledBaseColor,
    float sampledMetalness,
    float sampledSpecularRoughness,
    float sampledOpacity,
    float3 sampledEmissive)
{
    const float3 canonicalEmissive = openPBRMaterialInfo.emissionColor * openPBRMaterialInfo.emissionLuminance;

    OpenPBRSurfaceSample surface = (OpenPBRSurfaceSample)0;
    surface.openPBRMaterialDataIndex = materialInfo.openPBRMaterialDataIndex;
    surface.baseColor = sampledBaseColor;
    surface.baseMetalness = sampledMetalness;
    surface.specularRoughness = sampledSpecularRoughness;
    surface.coatColor = saturate(openPBRMaterialInfo.coatColor);
    surface.coatWeight = saturate(openPBRMaterialInfo.coatWeight);
    surface.coatRoughness = saturate(openPBRMaterialInfo.coatRoughness);
    surface.fuzzColor = saturate(openPBRMaterialInfo.fuzzColor);
    surface.fuzzWeight = saturate(openPBRMaterialInfo.fuzzWeight);
    surface.fuzzRoughness = saturate(openPBRMaterialInfo.fuzzRoughness);
    // sampledOpacity already carries the description's alpha (baseColorFactor.a, Material.h), which is what the row's
    // geometryOpacity holds too (the slab compiler's coverage): multiplying both counted it twice (BF-4).
    surface.opacity = saturate(sampledOpacity);
    surface.emissive = dot(sampledEmissive, sampledEmissive) > 0.0f ? sampledEmissive : canonicalEmissive;
    return surface;
}

OpenPBRSurfaceSample ResolveCanonicalOpenPBRSurface(
    MaterialInfo materialInfo,
    float3 sampledBaseColor,
    float sampledMetalness,
    float sampledSpecularRoughness,
    float sampledOpacity,
    float3 sampledEmissive)
{
    return ResolveCanonicalOpenPBRSurface(
        materialInfo,
        LoadOpenPBRMaterialInfo(materialInfo),
        sampledBaseColor,
        sampledMetalness,
        sampledSpecularRoughness,
        sampledOpacity,
        sampledEmissive);
}

OpenPBRSurfaceSample ResolveCanonicalOpenPBRSurface(
    MaterialEvalInfo materialInfo,
    OpenPBRMaterialInfo openPBRMaterialInfo,
    float3 sampledBaseColor,
    float sampledMetalness,
    float sampledSpecularRoughness,
    float sampledOpacity,
    float3 sampledEmissive)
{
    const float3 canonicalEmissive = openPBRMaterialInfo.emissionColor * openPBRMaterialInfo.emissionLuminance;

    OpenPBRSurfaceSample surface = (OpenPBRSurfaceSample)0;
    surface.openPBRMaterialDataIndex = materialInfo.openPBRMaterialDataIndex;
    surface.baseColor = sampledBaseColor;
    surface.baseMetalness = sampledMetalness;
    surface.specularRoughness = sampledSpecularRoughness;
    surface.coatColor = saturate(openPBRMaterialInfo.coatColor);
    surface.coatWeight = saturate(openPBRMaterialInfo.coatWeight);
    surface.coatRoughness = saturate(openPBRMaterialInfo.coatRoughness);
    surface.fuzzColor = saturate(openPBRMaterialInfo.fuzzColor);
    surface.fuzzWeight = saturate(openPBRMaterialInfo.fuzzWeight);
    surface.fuzzRoughness = saturate(openPBRMaterialInfo.fuzzRoughness);
    // sampledOpacity already carries the description's alpha (baseColorFactor.a, Material.h), which is what the row's
    // geometryOpacity holds too (the slab compiler's coverage): multiplying both counted it twice (BF-4).
    surface.opacity = saturate(sampledOpacity);
    surface.emissive = dot(sampledEmissive, sampledEmissive) > 0.0f ? sampledEmissive : canonicalEmissive;
    return surface;
}

OpenPBRSurfaceSample ResolveCanonicalOpenPBRSurface(
    MaterialEvalInfo materialInfo,
    float3 sampledBaseColor,
    float sampledMetalness,
    float sampledSpecularRoughness,
    float sampledOpacity,
    float3 sampledEmissive)
{
    return ResolveCanonicalOpenPBRSurface(
        materialInfo,
        LoadOpenPBRMaterialInfo(materialInfo),
        sampledBaseColor,
        sampledMetalness,
        sampledSpecularRoughness,
        sampledOpacity,
        sampledEmissive);
}

void PopulateLegacyMaterialInputsFromOpenPBRSurface(
    OpenPBRSurfaceSample surface,
    float3 normalWS,
    float ambientOcclusion,
    out MaterialInputs materialInputs)
{
    materialInputs.albedo = surface.baseColor;
    materialInputs.normalWS = normalWS;
    materialInputs.coatNormalWS = normalWS;
    materialInputs.emissive = surface.emissive;
    materialInputs.coatColor = surface.coatColor;
    materialInputs.metallic = surface.baseMetalness;
    materialInputs.roughness = surface.specularRoughness;
    materialInputs.coatWeight = surface.coatWeight;
    materialInputs.coatRoughness = surface.coatRoughness;
    materialInputs.fuzzColor = surface.fuzzColor;
    materialInputs.fuzzWeight = surface.fuzzWeight;
    materialInputs.fuzzRoughness = surface.fuzzRoughness;
    materialInputs.opacity = surface.opacity;
    materialInputs.ambientOcclusion = ambientOcclusion;
    materialInputs.openPBRMaterialDataIndex = surface.openPBRMaterialDataIndex;
}

// Build cotangent frame using explicit derivatives (no ddx/ddy)
float3x3 cotangent_frame_from_derivs(
    float3 N,
    float3 dpdx, float3 dpdy,
    float2 dUVdx, float2 dUVdy)
{
    float3 dp2perp = cross(dpdy, N);
    float3 dp1perp = cross(N, dpdx);

    float3 T = dp2perp * dUVdx.x + dp1perp * dUVdy.x;
    float3 B = dp2perp * dUVdx.y + dp1perp * dUVdy.y;

    float invmax = rsqrt(max(dot(T, T), dot(B, B)));
    return float3x3(T * invmax, B * invmax, N);
}

// Writes the active material debug view (materials.debug.v1) at a pixel; false when the view is not one of the module's.
bool MaterialWriteDebugView(uint2 pixel, uint view, MaterialInputs materialInputs)
{
    switch (view)
    {
    case MATERIALS_DEBUG_VIEW_NORMAL:
        MaterialsHostWriteDebugValue(pixel, materialInputs.normalWS * 0.5 + 0.5);
        return true;
    case MATERIALS_DEBUG_VIEW_BASE_COLOR:
        MaterialsHostWriteDebugValue(pixel, materialInputs.albedo);
        return true;
    case MATERIALS_DEBUG_VIEW_METALLIC:
        MaterialsHostWriteDebugValue(pixel, materialInputs.metallic.xxx);
        return true;
    case MATERIALS_DEBUG_VIEW_ROUGHNESS:
        MaterialsHostWriteDebugValue(pixel, materialInputs.roughness.xxx);
        return true;
    case MATERIALS_DEBUG_VIEW_EMISSIVE:
        MaterialsHostWriteDebugValue(pixel, materialInputs.emissive);
        return true;
    case MATERIALS_DEBUG_VIEW_AO:
        MaterialsHostWriteDebugValue(pixel, materialInputs.ambientOcclusion.xxx);
        return true;
    case MATERIALS_DEBUG_VIEW_GEOMETRIC_HEIGHT:
        MaterialsHostWriteDebugValue(pixel, materialInputs.geometricHeightDebug.xxx);
        return true;
    case MATERIALS_DEBUG_VIEW_SELECTED_MIP:
        if (materialInputs.selectedMaterialMipLevel != MATERIAL_DEBUG_INVALID_MIP_LEVEL)
        {
            MaterialsHostWriteDebugMip(pixel, materialInputs.selectedMaterialMipLevel, materialInputs.selectedMaterialMipMaxLevel);
        }
        return true;
    case MATERIALS_DEBUG_VIEW_PARALLAX_PIXELS:
        MaterialsHostWriteDebugValue(pixel, materialInputs.parallaxApplied != 0u ? 1.0f.xxx : 0.0f.xxx);
        return true;
    default:
        return false;
    }
}

void ApplyMaterialTextureFeedback(inout MaterialInputs materialInputs, MaterialsHostTextureFeedback feedback)
{
    MaterialsHostReadTextureFeedback(feedback, materialInputs.selectedMaterialMipLevel, materialInputs.selectedMaterialMipMaxLevel);
}

// Material texture sampling through the host's texture interface (materials.textures.v1, MaterialsShaders/include/
// materialTextures.hlsli). MaterialSample2DGrad is a plain sample, for textures the material evaluation resolved itself or
// samples with no streaming feedback.
float4 MaterialSample2DGrad(Texture2D<float4> tex, SamplerState samp, float2 uv, float2 dUVdx, float2 dUVdy)
{
    return tex.SampleGrad(samp, uv, dUVdx, dUVdy);
}
float MaterialSample2DGrad(Texture2D<float> tex, SamplerState samp, float2 uv, float2 dUVdx, float2 dUVdy)
{
    return tex.SampleGrad(samp, uv, dUVdx, dUVdy);
}

float4 MaterialSampleTextureGrad(Texture2D<float4> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx,
    float2 dUVdy, inout MaterialsHostTextureFeedback feedback)
{
    return MaterialsHostSampleGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy, feedback);
}
float MaterialSampleTextureGrad(Texture2D<float> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx,
    float2 dUVdy, inout MaterialsHostTextureFeedback feedback)
{
    return MaterialsHostSampleGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy, feedback);
}

// A sample whose selected-mip debug state the material's inputs carry (MaterialInputs.selectedMaterialMip*).
float4 MaterialSampleTextureGrad(Texture2D<float4> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx,
    float2 dUVdy, inout MaterialInputs materialInputs)
{
    MaterialsHostTextureFeedback feedback = MaterialsHostMakeTextureFeedback(
        materialInputs.selectedMaterialMipLevel, materialInputs.selectedMaterialMipMaxLevel);
    const float4 result = MaterialsHostSampleGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy, feedback);
    ApplyMaterialTextureFeedback(materialInputs, feedback);
    return result;
}
float MaterialSampleTextureGrad(Texture2D<float> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx,
    float2 dUVdy, inout MaterialInputs materialInputs)
{
    MaterialsHostTextureFeedback feedback = MaterialsHostMakeTextureFeedback(
        materialInputs.selectedMaterialMipLevel, materialInputs.selectedMaterialMipMaxLevel);
    const float result = MaterialsHostSampleGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy, feedback);
    ApplyMaterialTextureFeedback(materialInputs, feedback);
    return result;
}

float4 MaterialSampleTextureGrad(Texture2D<float4> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx,
    float2 dUVdy)
{
    return MaterialsHostSampleGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy);
}
float MaterialSampleTextureGrad(Texture2D<float> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx,
    float2 dUVdy)
{
    return MaterialsHostSampleGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy);
}

void InitializeMaterialSelectedMipDebug(inout MaterialInputs materialInputs)
{
    materialInputs.selectedMaterialMipLevel = MATERIAL_DEBUG_INVALID_MIP_LEVEL;
    materialInputs.selectedMaterialMipMaxLevel = 0u;
    materialInputs.parallaxApplied = 0u;
    materialInputs.terrainRvtDebugFlags = 0u;
    materialInputs.terrainRvtRequestedMip = MATERIAL_DEBUG_INVALID_MIP_LEVEL;
    materialInputs.terrainRvtResidentMip = MATERIAL_DEBUG_INVALID_MIP_LEVEL;
    materialInputs.terrainRvtPageTableIndex = 0xffffffffu;
    materialInputs.terrainRvtPhysicalPageIndex = 0xffffffffu;
    materialInputs.terrainRvtAtlasPoolIndex = 0xffffffffu;
    materialInputs.terrainRvtOwnerPageTableIndex = 0xffffffffu;
    materialInputs.terrainRvtFallbackReason = 0u;
    materialInputs.terrainRvtPageCoord = 0xffffffffu.xx;
    materialInputs.terrainRvtPageUv = 0.0f.xx;
    materialInputs.terrainRvtAtlasUv = 0.0f.xxx;
    materialInputs.terrainRvtPhysicalTileUv = 0.0f.xx;
    materialInputs.terrainRvtSampleAlbedo = 0.0f.xxx;
    materialInputs.terrainRvtSampleAlbedoPoint = 0.0f.xxx;
    materialInputs.terrainRvtSampleNormal = 0.0f.xxx;
    materialInputs.terrainRvtSampleMaterial = 0.0f.xxx;
    materialInputs.terrainRvtHeightScale = 0.0f;
    materialInputs.geometricHeightDebug = 0.0f;
    materialInputs.glintEnabled = 0u;
    materialInputs.glintParameters = float4(1.0e6f, 0.02f, 1.0f, 0.0f);
    materialInputs.glintUv = 0.0f.xx;
    materialInputs.glintDUVdx = 0.0f.xx;
    materialInputs.glintDUVdy = 0.0f.xx;
}

// The material's glint and the UV footprint its lattice lies in (MaterialInputs.glintUv).
void ApplyMaterialGlintInfo(in MaterialInfo materialInfo, float2 uv, float2 dUVdx, float2 dUVdy, inout MaterialInputs materialInputs)
{
    materialInputs.glintEnabled = materialInfo.glintEnabled;
    materialInputs.glintParameters = materialInfo.glintParameters;
    materialInputs.glintUv = uv;
    materialInputs.glintDUVdx = dUVdx;
    materialInputs.glintDUVdy = dUVdy;
}

void ApplyMaterialGlintInfo(in MaterialEvalInfo materialInfo, float2 uv, float2 dUVdx, float2 dUVdy, inout MaterialInputs materialInputs)
{
    materialInputs.glintEnabled = materialInfo.glintEnabled;
    materialInputs.glintParameters = materialInfo.glintParameters;
    materialInputs.glintUv = uv;
    materialInputs.glintDUVdx = dUVdx;
    materialInputs.glintDUVdy = dUVdy;
}





float ObjectReyesSampleAtlasHeightSmooth(Texture2D<float4> tex, SamplerState samp, float2 uv)
{
    return tex.SampleLevel(samp, saturate(uv), 0.0f).r;
}

float ObjectSurfaceHash21(float2 p)
{
    p = frac(p * float2(123.34f, 456.21f));
    p += dot(p, p + 45.32f);
    return frac(p.x * p.y);
}

float2 ObjectSurfaceWrapUv(float2 uv)
{
    return frac(uv);
}

float2 ObjectSurfaceHash22(float2 p)
{
    const float n = ObjectSurfaceHash21(p);
    return frac(float2(n, ObjectSurfaceHash21(p + n + 17.17f))) - 0.5f.xx;
}

struct ObjectSurfaceStochasticContext
{
    float2 uv;
    float2 dUVdx;
    float2 dUVdy;
    float2 offsets0;
    float2 offsets1;
    float2 offsets2;
    float3 weights;
};

ObjectSurfaceStochasticContext ObjectSurfaceBuildStochasticContext(float2 uv, float2 dUVdx, float2 dUVdy)
{
    ObjectSurfaceStochasticContext ctx;
    ctx.uv = uv;
    ctx.dUVdx = dUVdx;
    ctx.dUVdy = dUVdy;
    const float2 cell = floor(uv);
    ctx.offsets0 = ObjectSurfaceHash22(cell + float2(0.0f, 0.0f));
    ctx.offsets1 = ObjectSurfaceHash22(cell + float2(1.0f, 0.0f));
    ctx.offsets2 = ObjectSurfaceHash22(cell + float2(0.0f, 1.0f));
    const float2 f = frac(uv);
    ctx.weights = saturate(float3(1.0f - f.x - f.y, f.x, f.y));
    ctx.weights *= rcp(max(dot(ctx.weights, 1.0f.xxx), 1.0e-5f));
    return ctx;
}

float4 ObjectSurfaceSampleStochastic4(Texture2D<float4> tex, SamplerState samp, uint streamingTextureID, ObjectSurfaceStochasticContext ctx, inout MaterialsHostTextureFeedback feedback)
{
    float4 result = MaterialSampleTextureGrad(tex, samp, streamingTextureID, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets0), ctx.dUVdx, ctx.dUVdy, feedback) * ctx.weights.x;
    result += MaterialSampleTextureGrad(tex, samp, streamingTextureID, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets1), ctx.dUVdx, ctx.dUVdy, feedback) * ctx.weights.y;
    result += MaterialSampleTextureGrad(tex, samp, streamingTextureID, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets2), ctx.dUVdx, ctx.dUVdy, feedback) * ctx.weights.z;
    return result;
}

float4 ObjectSurfaceSampleStochastic4NoFeedback(Texture2D<float4> tex, SamplerState samp, ObjectSurfaceStochasticContext ctx)
{
    float4 result = MaterialSample2DGrad(tex, samp, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets0), ctx.dUVdx, ctx.dUVdy) * ctx.weights.x;
    result += MaterialSample2DGrad(tex, samp, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets1), ctx.dUVdx, ctx.dUVdy) * ctx.weights.y;
    result += MaterialSample2DGrad(tex, samp, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets2), ctx.dUVdx, ctx.dUVdy) * ctx.weights.z;
    return result;
}

float ObjectSurfaceSampleStochastic1(Texture2D<float> tex, SamplerState samp, uint streamingTextureID, ObjectSurfaceStochasticContext ctx, inout MaterialsHostTextureFeedback feedback)
{
    float result = MaterialSampleTextureGrad(tex, samp, streamingTextureID, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets0), ctx.dUVdx, ctx.dUVdy, feedback) * ctx.weights.x;
    result += MaterialSampleTextureGrad(tex, samp, streamingTextureID, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets1), ctx.dUVdx, ctx.dUVdy, feedback) * ctx.weights.y;
    result += MaterialSampleTextureGrad(tex, samp, streamingTextureID, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets2), ctx.dUVdx, ctx.dUVdy, feedback) * ctx.weights.z;
    return result;
}

float ObjectSurfaceSampleStochastic1NoFeedback(Texture2D<float> tex, SamplerState samp, ObjectSurfaceStochasticContext ctx)
{
    float result = MaterialSample2DGrad(tex, samp, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets0), ctx.dUVdx, ctx.dUVdy) * ctx.weights.x;
    result += MaterialSample2DGrad(tex, samp, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets1), ctx.dUVdx, ctx.dUVdy) * ctx.weights.y;
    result += MaterialSample2DGrad(tex, samp, ObjectSurfaceWrapUv(ctx.uv + ctx.offsets2), ctx.dUVdx, ctx.dUVdy) * ctx.weights.z;
    return result;
}

float3 ObjectSurfaceTriplanarWeights(float3 normalOS)
{
    float3 w = pow(abs(normalize(normalOS)), 4.0f.xxx);
    return w * rcp(max(w.x + w.y + w.z, 1.0e-5f));
}

void ObjectSurfaceProjection(
    uint projection,
    float3 positionOS,
    float3 dpdxOS,
    float3 dpdyOS,
    float density,
    out float2 uv,
    out float2 dUVdx,
    out float2 dUVdy)
{
    if (projection == 0u)
    {
        uv = positionOS.yz * density;
        dUVdx = dpdxOS.yz * density;
        dUVdy = dpdyOS.yz * density;
    }
    else if (projection == 1u)
    {
        uv = positionOS.zx * density;
        dUVdx = dpdxOS.zx * density;
        dUVdy = dpdyOS.zx * density;
    }
    else
    {
        uv = positionOS.xy * density;
        dUVdx = dpdxOS.xy * density;
        dUVdy = dpdyOS.xy * density;
    }
}


float4 ObjectSurfaceSampleTriplanar4(
    Texture2D<float4> tex,
    SamplerState samp,
    uint streamingTextureID,
    float3 positionOS,
    float3 normalOS,
    float3 dpdxOS,
    float3 dpdyOS,
    float density,
    inout MaterialsHostTextureFeedback feedback)
{
    const float3 weights = ObjectSurfaceTriplanarWeights(normalOS);
    float2 xUv;
    float2 xDdx;
    float2 xDdy;
    float2 yUv;
    float2 yDdx;
    float2 yDdy;
    float2 zUv;
    float2 zDdx;
    float2 zDdy;
    ObjectSurfaceProjection(0u, positionOS, dpdxOS, dpdyOS, density, xUv, xDdx, xDdy);
    ObjectSurfaceProjection(1u, positionOS, dpdxOS, dpdyOS, density, yUv, yDdx, yDdy);
    ObjectSurfaceProjection(2u, positionOS, dpdxOS, dpdyOS, density, zUv, zDdx, zDdy);
    if (streamingTextureID != 0u)
    {
        const uint currentImage = MaterialsHostStreamedImage(streamingTextureID);
        if (currentImage != 0xffffffffu)
        {
            Texture2D<float4> currentTexture = ResourceDescriptorHeap[NonUniformResourceIndex(currentImage)];
            MaterialsHostRecordTriplanarAccess(currentTexture, streamingTextureID,
                xDdx, xDdy, yDdx, yDdy, zDdx, zDdy, feedback);
            float4 currentResult = ObjectSurfaceSampleStochastic4NoFeedback(
                currentTexture, samp, ObjectSurfaceBuildStochasticContext(xUv, xDdx, xDdy)) * weights.x;
            currentResult += ObjectSurfaceSampleStochastic4NoFeedback(
                currentTexture, samp, ObjectSurfaceBuildStochasticContext(yUv, yDdx, yDdy)) * weights.y;
            currentResult += ObjectSurfaceSampleStochastic4NoFeedback(
                currentTexture, samp, ObjectSurfaceBuildStochasticContext(zUv, zDdx, zDdy)) * weights.z;
            return currentResult;
        }
    }
    MaterialsHostRecordTriplanarAccess(tex, streamingTextureID,
        xDdx, xDdy, yDdx, yDdy, zDdx, zDdy, feedback);
    float4 result = ObjectSurfaceSampleStochastic4NoFeedback(tex, samp, ObjectSurfaceBuildStochasticContext(xUv, xDdx, xDdy)) * weights.x;
    result += ObjectSurfaceSampleStochastic4NoFeedback(tex, samp, ObjectSurfaceBuildStochasticContext(yUv, yDdx, yDdy)) * weights.y;
    result += ObjectSurfaceSampleStochastic4NoFeedback(tex, samp, ObjectSurfaceBuildStochasticContext(zUv, zDdx, zDdy)) * weights.z;
    return result;
}

float ObjectSurfaceSampleTriplanarHeight(
    Texture2D<float> tex,
    SamplerState samp,
    uint streamingTextureID,
    float3 positionOS,
    float3 normalOS,
    float3 dpdxOS,
    float3 dpdyOS,
    float density,
    inout MaterialsHostTextureFeedback feedback)
{
    const float3 weights = ObjectSurfaceTriplanarWeights(normalOS);
    float2 xUv;
    float2 xDdx;
    float2 xDdy;
    float2 yUv;
    float2 yDdx;
    float2 yDdy;
    float2 zUv;
    float2 zDdx;
    float2 zDdy;
    ObjectSurfaceProjection(0u, positionOS, dpdxOS, dpdyOS, density, xUv, xDdx, xDdy);
    ObjectSurfaceProjection(1u, positionOS, dpdxOS, dpdyOS, density, yUv, yDdx, yDdy);
    ObjectSurfaceProjection(2u, positionOS, dpdxOS, dpdyOS, density, zUv, zDdx, zDdy);
    if (streamingTextureID != 0u)
    {
        const uint currentImage = MaterialsHostStreamedImage(streamingTextureID);
        if (currentImage != 0xffffffffu)
        {
            Texture2D<float> currentTexture = ResourceDescriptorHeap[NonUniformResourceIndex(currentImage)];
            MaterialsHostRecordTriplanarAccess(currentTexture, streamingTextureID,
                xDdx, xDdy, yDdx, yDdy, zDdx, zDdy, feedback);
            float currentResult = ObjectSurfaceSampleStochastic1NoFeedback(
                currentTexture, samp, ObjectSurfaceBuildStochasticContext(xUv, xDdx, xDdy)) * weights.x;
            currentResult += ObjectSurfaceSampleStochastic1NoFeedback(
                currentTexture, samp, ObjectSurfaceBuildStochasticContext(yUv, yDdx, yDdy)) * weights.y;
            currentResult += ObjectSurfaceSampleStochastic1NoFeedback(
                currentTexture, samp, ObjectSurfaceBuildStochasticContext(zUv, zDdx, zDdy)) * weights.z;
            return currentResult;
        }
    }
    MaterialsHostRecordTriplanarAccess(tex, streamingTextureID,
        xDdx, xDdy, yDdx, yDdy, zDdx, zDdy, feedback);
    float result = ObjectSurfaceSampleStochastic1NoFeedback(tex, samp, ObjectSurfaceBuildStochasticContext(xUv, xDdx, xDdy)) * weights.x;
    result += ObjectSurfaceSampleStochastic1NoFeedback(tex, samp, ObjectSurfaceBuildStochasticContext(yUv, yDdx, yDdy)) * weights.y;
    result += ObjectSurfaceSampleStochastic1NoFeedback(tex, samp, ObjectSurfaceBuildStochasticContext(zUv, zDdx, zDdy)) * weights.z;
    return result;
}

#define MATERIAL_MAX_UNIQUE_UV_SETS 8u
#define MATERIAL_INVALID_UV_CACHE_INDEX 0xffffffffu
#define OPENPBR_TEXTURE_SLOT_COUNT 6u

enum OpenPBRTextureSlot
{
    OPENPBR_TEXTURE_SLOT_COAT_COLOR = 0,
    OPENPBR_TEXTURE_SLOT_COAT_WEIGHT = 1,
    OPENPBR_TEXTURE_SLOT_COAT_ROUGHNESS = 2,
    OPENPBR_TEXTURE_SLOT_FUZZ_COLOR = 3,
    OPENPBR_TEXTURE_SLOT_FUZZ_WEIGHT = 4,
    OPENPBR_TEXTURE_SLOT_FUZZ_ROUGHNESS = 5
};

enum MaterialTextureSlot
{
    MATERIAL_TEXTURE_SLOT_BASE_COLOR = 0,
    MATERIAL_TEXTURE_SLOT_OPACITY = 1,
    MATERIAL_TEXTURE_SLOT_METALLIC = 2,
    MATERIAL_TEXTURE_SLOT_ROUGHNESS = 3,
    MATERIAL_TEXTURE_SLOT_NORMAL = 4,
    MATERIAL_TEXTURE_SLOT_AO = 5,
    MATERIAL_TEXTURE_SLOT_EMISSIVE = 6,
    MATERIAL_TEXTURE_SLOT_HEIGHT = 7,
    MATERIAL_TEXTURE_SLOT_COUNT = 8
};

struct MaterialUvSample
{
    uint uvSetIndex;
    float2 uv;
    float2 dUVdx;
    float2 dUVdy;
};

struct MaterialUvCache
{
    uint count;
    MaterialUvSample samples[MATERIAL_MAX_UNIQUE_UV_SETS];
};

// The sample at a cache index. A material evaluation variant whose material samples one UV set (MATERIAL_EVAL_SINGLE_UV_SET:
// MaterialCompileMultipleUvSets is clear) holds that set at index 0 and reads it with a constant index. A runtime index
// into the cache kept its arrays in indexable memory: on Zorah, about 50 registers of the eval shader's 244.
MaterialUvSample MaterialUvCacheAt(in MaterialUvCache cache, uint index)
{
#if defined(MATERIAL_EVAL_SINGLE_UV_SET)
    return cache.samples[0];
#else
    return cache.samples[index];
#endif
}

// Object-space (model-space) normal maps. In material evaluation this is a property of the variant
// (MaterialCompileObjectSpaceNormalMap -> PSO_OBJECT_SPACE_NORMAL_MAP), so the others don't compile that path: it samples
// outside the streaming feedback scope and holds the normal matrix across the sampling.
bool MaterialUsesObjectSpaceNormalMap(uint materialFlags)
{
#if defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL) && !defined(PSO_TERRAIN)
#if defined(PSO_OBJECT_SPACE_NORMAL_MAP)
    return true;
#else
    return false;
#endif
#else
    return (materialFlags & MATERIAL_OBJECT_SPACE_NORMAL_MAP) != 0u;
#endif
}

struct MaterialUvBindings
{
    uint cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_COUNT];
    uint openPBRCacheIndexBySlot[OPENPBR_TEXTURE_SLOT_COUNT];
    uint tbnCacheIndex;
    uint heightCacheIndex;
    bool hasTbnSource;
    bool hasHeightSource;
};

void InitializeMaterialUvBindings(out MaterialUvBindings bindings)
{
    bindings = (MaterialUvBindings)0;

    [unroll]
    for (uint slot = 0u; slot < MATERIAL_TEXTURE_SLOT_COUNT; ++slot)
    {
        bindings.cacheIndexBySlot[slot] = MATERIAL_INVALID_UV_CACHE_INDEX;
    }

    [unroll]
    for (uint slot = 0u; slot < OPENPBR_TEXTURE_SLOT_COUNT; ++slot)
    {
        bindings.openPBRCacheIndexBySlot[slot] = MATERIAL_INVALID_UV_CACHE_INDEX;
    }

    bindings.tbnCacheIndex = MATERIAL_INVALID_UV_CACHE_INDEX;
    bindings.heightCacheIndex = MATERIAL_INVALID_UV_CACHE_INDEX;
    bindings.hasTbnSource = false;
    bindings.hasHeightSource = false;
}

MaterialUvSample MakeDefaultMaterialUvSample()
{
    MaterialUvSample sample = (MaterialUvSample)0;
    sample.uvSetIndex = 0u;
    return sample;
}

// Applies the material's KHR_texture_transform (materialUvTransform.hlsli) to every UV set a cache holds, so each texture
// slot and the UV-derived tangent frame see transformed UVs. Called once, where the cache is built for the material. The
// object Reyes height atlas UV set is a baked atlas, not a material texture mapping, and keeps its UVs.
void ApplyMaterialUvTransformToCache(
    inout MaterialUvCache cache,
    float4 linearDelta,
    float2 offset,
    bool skipAtlasUvSet,
    uint atlasUvSetIndex)
{
    if (!any(linearDelta != 0.0f) && !any(offset != 0.0f))
    {
        return;
    }

    [unroll]
    for (uint i = 0u; i < MATERIAL_MAX_UNIQUE_UV_SETS; ++i)
    {
        if (i >= cache.count || (skipAtlasUvSet && cache.samples[i].uvSetIndex == atlasUvSetIndex))
        {
            continue;
        }
        cache.samples[i].uv = ApplyMaterialUvTransformToUv(linearDelta, offset, cache.samples[i].uv);
        cache.samples[i].dUVdx = ApplyMaterialUvTransformToGradient(linearDelta, cache.samples[i].dUVdx);
        cache.samples[i].dUVdy = ApplyMaterialUvTransformToGradient(linearDelta, cache.samples[i].dUVdy);
    }
}

void ApplyMaterialUvTransformToCache(inout MaterialUvCache cache, MaterialInfo materialInfo)
{
    ApplyMaterialUvTransformToCache(
        cache,
        materialInfo.uvTransformLinearDelta,
        materialInfo.uvTransformOffset,
        materialInfo.objectSurfaceSamplingMode == 2u && (materialInfo.materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u,
        materialInfo.heightUvSetIndex);
}

void ApplyMaterialUvTransformToCache(inout MaterialUvCache cache, MaterialEvalInfo materialInfo)
{
    ApplyMaterialUvTransformToCache(
        cache,
        materialInfo.uvTransformLinearDelta,
        materialInfo.uvTransformOffset,
        materialInfo.objectSurfaceSamplingMode == 2u && (materialInfo.materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u,
        materialInfo.heightUvSetIndex);
}

MaterialUvCache BuildSingleUvCache(float2 uv, float2 dUVdx, float2 dUVdy)
{
    MaterialUvCache cache = (MaterialUvCache)0;
    cache.count = 1u;
    cache.samples[0].uvSetIndex = 0u;
    cache.samples[0].uv = uv;
    cache.samples[0].dUVdx = dUVdx;
    cache.samples[0].dUVdy = dUVdy;
    return cache;
}

static const uint OPENPBR_INVALID_TEXTURE_INDEX = 0xffffffffu;

bool HasOpenPBRTexture(uint textureIndex, uint samplerIndex)
{
    return textureIndex != OPENPBR_INVALID_TEXTURE_INDEX && samplerIndex != OPENPBR_INVALID_TEXTURE_INDEX;
}

MaterialUvSample ResolveOpenPBRTextureUv(
    in MaterialUvCache uvCache,
    uint cacheIndex,
    uint uvSetIndex,
    bool hasParallaxResolvedUv,
    uint parallaxUvSetIndex,
    float2 parallaxUv,
    float2 parallaxDUdx,
    float2 parallaxDUdy)
{
    if (hasParallaxResolvedUv && uvSetIndex == parallaxUvSetIndex)
    {
        MaterialUvSample sample = (MaterialUvSample)0;
        sample.uvSetIndex = uvSetIndex;
        sample.uv = parallaxUv;
        sample.dUVdx = parallaxDUdx;
        sample.dUVdy = parallaxDUdy;
        return sample;
    }

    if (cacheIndex == MATERIAL_INVALID_UV_CACHE_INDEX || cacheIndex >= uvCache.count)
    {
        return MakeDefaultMaterialUvSample();
    }

    return MaterialUvCacheAt(uvCache, cacheIndex);
}

float4 SampleOpenPBRTexture(uint textureIndex, uint samplerIndex, uint streamingTextureID, MaterialUvSample uvSample, inout MaterialInputs materialInputs)
{
    Texture2D<float4> textureHandle = ResourceDescriptorHeap[NonUniformResourceIndex(textureIndex)];
    SamplerState samplerHandle = SamplerDescriptorHeap[NonUniformResourceIndex(samplerIndex)];
    return MaterialSampleTextureGrad(textureHandle, samplerHandle, streamingTextureID, uvSample.uv, uvSample.dUVdx, uvSample.dUVdy, materialInputs);
}

float3 SampleOpenPBRColorTexture(
    uint textureIndex,
    uint samplerIndex,
    uint streamingTextureID,
    uint4 channels,
    MaterialUvSample uvSample,
    inout MaterialInputs materialInputs)
{
    if (!HasOpenPBRTexture(textureIndex, samplerIndex))
    {
        return float3(1.0f, 1.0f, 1.0f);
    }

    const float4 sampleValue = SampleOpenPBRTexture(textureIndex, samplerIndex, streamingTextureID, uvSample, materialInputs);
    return float3(
        DynamicSwizzle(sampleValue, channels.x),
        DynamicSwizzle(sampleValue, channels.y),
        DynamicSwizzle(sampleValue, channels.z));
}

float SampleOpenPBRScalarTexture(
    uint textureIndex,
    uint samplerIndex,
    uint streamingTextureID,
    uint channel,
    MaterialUvSample uvSample,
    inout MaterialInputs materialInputs)
{
    if (!HasOpenPBRTexture(textureIndex, samplerIndex))
    {
        return 1.0f;
    }

    const float4 sampleValue = SampleOpenPBRTexture(textureIndex, samplerIndex, streamingTextureID, uvSample, materialInputs);
    return DynamicSwizzle(sampleValue, channel);
}

void ApplyOpenPBRTextureSampling(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    bool hasParallaxResolvedUv,
    uint parallaxUvSetIndex,
    float2 parallaxUv,
    float2 parallaxDUdx,
    float2 parallaxDUdy,
    in OpenPBRMaterialInfo openPBRMaterialInfo,
    inout OpenPBRSurfaceSample surface,
    inout MaterialInputs materialInputs)
{
#if defined(PSO_OPENPBR_COAT_TEXTURES)
    const MaterialUvSample coatColorUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[0],
        openPBRMaterialInfo.coatColorUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    const MaterialUvSample coatWeightUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[1],
        openPBRMaterialInfo.coatWeightUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    const MaterialUvSample coatRoughnessUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[2],
        openPBRMaterialInfo.coatRoughnessUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    surface.coatColor *= SampleOpenPBRColorTexture(
        openPBRMaterialInfo.coatColorTextureIndex,
        openPBRMaterialInfo.coatColorSamplerIndex,
        openPBRMaterialInfo.coatColorStreamingTextureID,
        openPBRMaterialInfo.coatColorChannels,
        coatColorUv,
        materialInputs);
    surface.coatWeight *= SampleOpenPBRScalarTexture(
        openPBRMaterialInfo.coatWeightTextureIndex,
        openPBRMaterialInfo.coatWeightSamplerIndex,
        openPBRMaterialInfo.coatWeightStreamingTextureID,
        openPBRMaterialInfo.coatWeightChannel,
        coatWeightUv,
        materialInputs);
    surface.coatRoughness *= SampleOpenPBRScalarTexture(
        openPBRMaterialInfo.coatRoughnessTextureIndex,
        openPBRMaterialInfo.coatRoughnessSamplerIndex,
        openPBRMaterialInfo.coatRoughnessStreamingTextureID,
        openPBRMaterialInfo.coatRoughnessChannel,
        coatRoughnessUv,
        materialInputs);
    surface.coatColor = saturate(surface.coatColor);
    surface.coatWeight = saturate(surface.coatWeight);
    surface.coatRoughness = saturate(surface.coatRoughness);
#endif

#if defined(PSO_OPENPBR_FUZZ_TEXTURES)
    const MaterialUvSample fuzzColorUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[3],
        openPBRMaterialInfo.fuzzColorUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    const MaterialUvSample fuzzWeightUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[4],
        openPBRMaterialInfo.fuzzWeightUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    const MaterialUvSample fuzzRoughnessUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[5],
        openPBRMaterialInfo.fuzzRoughnessUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    surface.fuzzColor *= SampleOpenPBRColorTexture(
        openPBRMaterialInfo.fuzzColorTextureIndex,
        openPBRMaterialInfo.fuzzColorSamplerIndex,
        openPBRMaterialInfo.fuzzColorStreamingTextureID,
        openPBRMaterialInfo.fuzzColorChannels,
        fuzzColorUv,
        materialInputs);
    surface.fuzzWeight *= SampleOpenPBRScalarTexture(
        openPBRMaterialInfo.fuzzWeightTextureIndex,
        openPBRMaterialInfo.fuzzWeightSamplerIndex,
        openPBRMaterialInfo.fuzzWeightStreamingTextureID,
        openPBRMaterialInfo.fuzzWeightChannel,
        fuzzWeightUv,
        materialInputs);
    surface.fuzzRoughness *= SampleOpenPBRScalarTexture(
        openPBRMaterialInfo.fuzzRoughnessTextureIndex,
        openPBRMaterialInfo.fuzzRoughnessSamplerIndex,
        openPBRMaterialInfo.fuzzRoughnessStreamingTextureID,
        openPBRMaterialInfo.fuzzRoughnessChannel,
        fuzzRoughnessUv,
        materialInputs);
    surface.fuzzColor = saturate(surface.fuzzColor);
    surface.fuzzWeight = saturate(surface.fuzzWeight);
    surface.fuzzRoughness = saturate(surface.fuzzRoughness);
#endif
}

void ApplyOpenPBRTextureSamplingSpecialized(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    bool hasParallaxResolvedUv,
    uint parallaxUvSetIndex,
    float2 parallaxUv,
    float2 parallaxDUdx,
    float2 parallaxDUdy,
    in OpenPBRMaterialInfo openPBRMaterialInfo,
    inout OpenPBRSurfaceSample surface,
    inout MaterialInputs materialInputs)
{
#if defined(PSO_OPENPBR_COAT_COLOR_TEXTURE)
    const MaterialUvSample coatColorUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[0],
        openPBRMaterialInfo.coatColorUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    surface.coatColor *= SampleOpenPBRColorTexture(
        openPBRMaterialInfo.coatColorTextureIndex,
        openPBRMaterialInfo.coatColorSamplerIndex,
        openPBRMaterialInfo.coatColorStreamingTextureID,
        openPBRMaterialInfo.coatColorChannels,
        coatColorUv,
        materialInputs);
#endif

#if defined(PSO_OPENPBR_COAT_WEIGHT_TEXTURE)
    const MaterialUvSample coatWeightUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[1],
        openPBRMaterialInfo.coatWeightUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    surface.coatWeight *= SampleOpenPBRScalarTexture(
        openPBRMaterialInfo.coatWeightTextureIndex,
        openPBRMaterialInfo.coatWeightSamplerIndex,
        openPBRMaterialInfo.coatWeightStreamingTextureID,
        openPBRMaterialInfo.coatWeightChannel,
        coatWeightUv,
        materialInputs);
#endif

#if defined(PSO_OPENPBR_COAT_ROUGHNESS_TEXTURE)
    const MaterialUvSample coatRoughnessUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[2],
        openPBRMaterialInfo.coatRoughnessUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    surface.coatRoughness *= SampleOpenPBRScalarTexture(
        openPBRMaterialInfo.coatRoughnessTextureIndex,
        openPBRMaterialInfo.coatRoughnessSamplerIndex,
        openPBRMaterialInfo.coatRoughnessStreamingTextureID,
        openPBRMaterialInfo.coatRoughnessChannel,
        coatRoughnessUv,
        materialInputs);
#endif

#if defined(PSO_OPENPBR_FUZZ_COLOR_TEXTURE)
    const MaterialUvSample fuzzColorUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[3],
        openPBRMaterialInfo.fuzzColorUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    surface.fuzzColor *= SampleOpenPBRColorTexture(
        openPBRMaterialInfo.fuzzColorTextureIndex,
        openPBRMaterialInfo.fuzzColorSamplerIndex,
        openPBRMaterialInfo.fuzzColorStreamingTextureID,
        openPBRMaterialInfo.fuzzColorChannels,
        fuzzColorUv,
        materialInputs);
#endif

#if defined(PSO_OPENPBR_FUZZ_WEIGHT_TEXTURE)
    const MaterialUvSample fuzzWeightUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[4],
        openPBRMaterialInfo.fuzzWeightUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    surface.fuzzWeight *= SampleOpenPBRScalarTexture(
        openPBRMaterialInfo.fuzzWeightTextureIndex,
        openPBRMaterialInfo.fuzzWeightSamplerIndex,
        openPBRMaterialInfo.fuzzWeightStreamingTextureID,
        openPBRMaterialInfo.fuzzWeightChannel,
        fuzzWeightUv,
        materialInputs);
#endif

#if defined(PSO_OPENPBR_FUZZ_ROUGHNESS_TEXTURE)
    const MaterialUvSample fuzzRoughnessUv = ResolveOpenPBRTextureUv(
        uvCache,
        uvBindings.openPBRCacheIndexBySlot[5],
        openPBRMaterialInfo.fuzzRoughnessUvSetIndex,
        hasParallaxResolvedUv,
        parallaxUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    surface.fuzzRoughness *= SampleOpenPBRScalarTexture(
        openPBRMaterialInfo.fuzzRoughnessTextureIndex,
        openPBRMaterialInfo.fuzzRoughnessSamplerIndex,
        openPBRMaterialInfo.fuzzRoughnessStreamingTextureID,
        openPBRMaterialInfo.fuzzRoughnessChannel,
        fuzzRoughnessUv,
        materialInputs);
#endif

    surface.coatColor = saturate(surface.coatColor);
    surface.coatWeight = saturate(surface.coatWeight);
    surface.coatRoughness = saturate(surface.coatRoughness);
    surface.fuzzColor = saturate(surface.fuzzColor);
    surface.fuzzWeight = saturate(surface.fuzzWeight);
    surface.fuzzRoughness = saturate(surface.fuzzRoughness);
}

bool MaterialSlotEnabled(MaterialInfo materialInfo, uint materialFlags, MaterialTextureSlot slot)
{
    switch (slot)
    {
    case MATERIAL_TEXTURE_SLOT_BASE_COLOR:
        return (materialFlags & MATERIAL_BASE_COLOR_TEXTURE) != 0u;
    case MATERIAL_TEXTURE_SLOT_OPACITY:
        return (materialFlags & MATERIAL_OPACITY_TEXTURE) != 0u;
    case MATERIAL_TEXTURE_SLOT_METALLIC:
        return (materialFlags & MATERIAL_METALLIC_TEXTURE) != 0u;
    case MATERIAL_TEXTURE_SLOT_ROUGHNESS:
        return (materialFlags & MATERIAL_ROUGHNESS_TEXTURE) != 0u;
    case MATERIAL_TEXTURE_SLOT_NORMAL:
        return (materialFlags & MATERIAL_NORMAL_MAP) != 0u;
    case MATERIAL_TEXTURE_SLOT_AO:
        return (materialFlags & MATERIAL_AO_TEXTURE) != 0u;
    case MATERIAL_TEXTURE_SLOT_EMISSIVE:
        return (materialFlags & MATERIAL_EMISSIVE_TEXTURE) != 0u;
    case MATERIAL_TEXTURE_SLOT_HEIGHT:
        return (materialFlags & (MATERIAL_PARALLAX | MATERIAL_GEOMETRIC_DISPLACEMENT)) != 0u &&
            (((materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u) || ((materialFlags & MATERIAL_BASE_COLOR_TEXTURE) != 0u));
    default:
        return false;
    }
}

bool MaterialSlotEnabled(MaterialEvalInfo materialInfo, uint materialFlags, MaterialTextureSlot slot)
{
    return MaterialSlotEnabled((MaterialInfo)0, materialFlags, slot);
}

uint MaterialSlotUvSetIndex(MaterialInfo materialInfo, MaterialTextureSlot slot)
{
    switch (slot)
    {
    case MATERIAL_TEXTURE_SLOT_BASE_COLOR:
        return materialInfo.baseColorUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_OPACITY:
        return materialInfo.opacityUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_METALLIC:
        return materialInfo.metallicUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_ROUGHNESS:
        return materialInfo.roughnessUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_NORMAL:
        return materialInfo.normalUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_AO:
        return materialInfo.aoUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_EMISSIVE:
        return materialInfo.emissiveUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_HEIGHT:
        return (materialInfo.materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u
            ? materialInfo.baseColorUvSetIndex
            : materialInfo.heightUvSetIndex;
    default:
        return 0u;
    }
}

uint MaterialSlotUvSetIndex(MaterialEvalInfo materialInfo, MaterialTextureSlot slot)
{
    switch (slot)
    {
    case MATERIAL_TEXTURE_SLOT_BASE_COLOR:
        return materialInfo.baseColorUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_OPACITY:
        return materialInfo.opacityUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_METALLIC:
        return materialInfo.metallicUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_ROUGHNESS:
        return materialInfo.roughnessUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_NORMAL:
        return materialInfo.normalUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_AO:
        return materialInfo.aoUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_EMISSIVE:
        return materialInfo.emissiveUvSetIndex;
    case MATERIAL_TEXTURE_SLOT_HEIGHT:
        return (materialInfo.materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u
            ? materialInfo.baseColorUvSetIndex
            : materialInfo.heightUvSetIndex;
    default:
        return 0u;
    }
}

uint MaterialSlotStreamingTextureID(MaterialInfo materialInfo, MaterialTextureSlot slot)
{
    switch (slot)
    {
    case MATERIAL_TEXTURE_SLOT_BASE_COLOR:
        return materialInfo.baseColorStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_OPACITY:
        return materialInfo.opacityStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_METALLIC:
        return materialInfo.metallicStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_ROUGHNESS:
        return materialInfo.roughnessStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_NORMAL:
        return materialInfo.normalStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_AO:
        return materialInfo.aoStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_EMISSIVE:
        return materialInfo.emissiveStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_HEIGHT:
        return (materialInfo.materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u
            ? materialInfo.baseColorStreamingTextureID
            : materialInfo.heightStreamingTextureID;
    default:
        return 0u;
    }
}

uint MaterialSlotStreamingTextureID(MaterialEvalInfo materialInfo, MaterialTextureSlot slot)
{
    switch (slot)
    {
    case MATERIAL_TEXTURE_SLOT_BASE_COLOR:
        return materialInfo.baseColorStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_OPACITY:
        return materialInfo.opacityStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_METALLIC:
        return materialInfo.metallicStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_ROUGHNESS:
        return materialInfo.roughnessStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_NORMAL:
        return materialInfo.normalStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_AO:
        return materialInfo.aoStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_EMISSIVE:
        return materialInfo.emissiveStreamingTextureID;
    case MATERIAL_TEXTURE_SLOT_HEIGHT:
        return (materialInfo.materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u
            ? materialInfo.baseColorStreamingTextureID
            : materialInfo.heightStreamingTextureID;
    default:
        return 0u;
    }
}

uint OpenPBRSlotStreamingTextureID(OpenPBRMaterialInfo openPBRMaterialInfo, OpenPBRTextureSlot slot)
{
    switch (slot)
    {
    case OPENPBR_TEXTURE_SLOT_COAT_COLOR:
        return openPBRMaterialInfo.coatColorStreamingTextureID;
    case OPENPBR_TEXTURE_SLOT_COAT_WEIGHT:
        return openPBRMaterialInfo.coatWeightStreamingTextureID;
    case OPENPBR_TEXTURE_SLOT_COAT_ROUGHNESS:
        return openPBRMaterialInfo.coatRoughnessStreamingTextureID;
    case OPENPBR_TEXTURE_SLOT_FUZZ_COLOR:
        return openPBRMaterialInfo.fuzzColorStreamingTextureID;
    case OPENPBR_TEXTURE_SLOT_FUZZ_WEIGHT:
        return openPBRMaterialInfo.fuzzWeightStreamingTextureID;
    case OPENPBR_TEXTURE_SLOT_FUZZ_ROUGHNESS:
        return openPBRMaterialInfo.fuzzRoughnessStreamingTextureID;
    default:
        return 0u;
    }
}

uint FindMaterialUvCacheIndex(in MaterialUvCache cache, uint uvSetIndex)
{
    [unroll]
    for (uint i = 0u; i < MATERIAL_MAX_UNIQUE_UV_SETS; ++i)
    {
        if (i >= cache.count)
        {
            break;
        }
        if (cache.samples[i].uvSetIndex == uvSetIndex)
        {
            return i;
        }
    }

    return MATERIAL_INVALID_UV_CACHE_INDEX;
}

MaterialUvBindings BuildMaterialUvBindings(MaterialInfo materialInfo, uint materialFlags, in MaterialUvCache cache)
{
    MaterialUvBindings bindings;
    InitializeMaterialUvBindings(bindings);

    uint uv0CacheIndex = FindMaterialUvCacheIndex(cache, 0u);

    [unroll]
    for (uint slot = 0u; slot < MATERIAL_TEXTURE_SLOT_COUNT; ++slot)
    {
        MaterialTextureSlot textureSlot = (MaterialTextureSlot)slot;
        if (!MaterialSlotEnabled(materialInfo, materialFlags, textureSlot))
        {
            continue;
        }

        uint cacheIndex = FindMaterialUvCacheIndex(cache, MaterialSlotUvSetIndex(materialInfo, textureSlot));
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

        uint cacheIndex = FindMaterialUvCacheIndex(cache, coatUvSetIndices[coatSlot]);
        if (cacheIndex == MATERIAL_INVALID_UV_CACHE_INDEX)
        {
            cacheIndex = uv0CacheIndex;
        }

        bindings.openPBRCacheIndexBySlot[coatSlot] = cacheIndex;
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

        uint cacheIndex = FindMaterialUvCacheIndex(cache, fuzzUvSetIndices[fuzzSlot]);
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

    return bindings;
}

MaterialUvSample GetBoundUvSample(in MaterialUvCache cache, in MaterialUvBindings bindings, MaterialTextureSlot slot)
{
    uint cacheIndex = bindings.cacheIndexBySlot[slot];
    if (cacheIndex == MATERIAL_INVALID_UV_CACHE_INDEX || cacheIndex >= cache.count)
    {
        return MakeDefaultMaterialUvSample();
    }

    return MaterialUvCacheAt(cache, cacheIndex);
}

// The UV a material's glint lattice lies in: the base colour's, else UV set 0 (a glint needs no texture).
MaterialUvSample GetGlintUvSample(in MaterialUvCache cache, in MaterialUvBindings bindings)
{
    uint cacheIndex = bindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_BASE_COLOR];
    if (cacheIndex == MATERIAL_INVALID_UV_CACHE_INDEX || cacheIndex >= cache.count)
    {
        cacheIndex = FindMaterialUvCacheIndex(cache, 0u);
    }
    if (cacheIndex == MATERIAL_INVALID_UV_CACHE_INDEX || cacheIndex >= cache.count)
    {
        return MakeDefaultMaterialUvSample();
    }
    return MaterialUvCacheAt(cache, cacheIndex);
}

MaterialUvSample ResolveMaterialUvSample(
    in MaterialUvCache cache,
    in MaterialUvBindings bindings,
    MaterialTextureSlot slot)
{
    return GetBoundUvSample(cache, bindings, slot);
}

MaterialUvSample ResolveMaterialUvSample(
    in MaterialUvCache cache,
    in MaterialUvBindings bindings,
    MaterialTextureSlot slot,
    bool hasParallaxResolvedUv,
    float2 parallaxUv,
    float2 parallaxDUdx,
    float2 parallaxDUdy)
{
    MaterialUvSample sample = GetBoundUvSample(cache, bindings, slot);
    if (hasParallaxResolvedUv && bindings.cacheIndexBySlot[slot] == bindings.heightCacheIndex)
    {
        sample.uv = parallaxUv;
        sample.dUVdx = parallaxDUdx;
        sample.dUVdy = parallaxDUdy;
    }

    return sample;
}

// Opens a material evaluation's texture streaming feedback scope: writes the material's finest footprint over its UV sets
// once, and the samples inside write nothing of their own. Nested scopes write nothing.
void BeginMaterialStreamingFeedback(uint streamingFeedbackSlot, in MaterialUvCache cache)
{
    const bool outermost = MaterialsHostEnterMaterialFeedback();
    if (!outermost || cache.count == 0u) {
        return;
    }
    float finest = 3.0e38f;
#if defined(MATERIAL_EVAL_SINGLE_UV_SET)
    finest = MaterialStreamingFootprintLog2(cache.samples[0].dUVdx, cache.samples[0].dUVdy);
#else
    [unroll]
    for (uint index = 0u; index < MATERIAL_MAX_UNIQUE_UV_SETS; ++index)
    {
        if (index < cache.count)
        {
            finest = min(finest, MaterialStreamingFootprintLog2(cache.samples[index].dUVdx, cache.samples[index].dUVdy));
        }
    }
#endif
    MaterialsHostRecordMaterialFootprint(streamingFeedbackSlot, finest);
}

// Object-space triplanar projection: the finest of the three planes' footprints.
void BeginMaterialStreamingFeedbackTriplanar(uint streamingFeedbackSlot, float3 dpdxOS, float3 dpdyOS, float density)
{
    const bool outermost = MaterialsHostEnterMaterialFeedback();
    if (!outermost) {
        return;
    }
    const float x = MaterialStreamingFootprintLog2(dpdxOS.yz * density, dpdyOS.yz * density);
    const float y = MaterialStreamingFootprintLog2(dpdxOS.zx * density, dpdyOS.zx * density);
    const float z = MaterialStreamingFootprintLog2(dpdxOS.xy * density, dpdyOS.xy * density);
    MaterialsHostRecordMaterialFootprint(streamingFeedbackSlot, min(x, min(y, z)));
}

float3x3 BuildMaterialTBN(
    in MaterialUvCache cache,
    in MaterialUvBindings bindings,
    in float3 normalWSBase,
    in float3 dpdx,
    in float3 dpdy)
{
    MaterialUvSample tbnUv = MaterialUvCacheAt(cache, bindings.tbnCacheIndex);
    return cotangent_frame_from_derivs(normalWSBase.xyz, dpdx, dpdy, tbnUv.dUVdx, tbnUv.dUVdy);
}

float3x3 BuildMaterialTBNFromVertexTangent(
    in MaterialUvCache cache,
    in MaterialUvBindings bindings,
    in float3 normalWSBase,
    in float3 dpdx,
    in float3 dpdy,
    in float4 tangentWS)
{
    if (abs(tangentWS.w) > 0.5f && dot(tangentWS.xyz, tangentWS.xyz) > 1.0e-8f)
    {
        const float3 N = normalize(normalWSBase);
        const float3 T = normalize(tangentWS.xyz - N * dot(N, tangentWS.xyz));
        const float3 B = normalize(cross(T, N)) * (tangentWS.w < 0.0f ? -1.0f : 1.0f);
        return float3x3(T, B, N);
    }

    return BuildMaterialTBN(cache, bindings, normalWSBase, dpdx, dpdy);
}

float SampleMaterialGeometricHeightDebug(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    in MaterialInfo materialInfo,
    in uint materialFlags,
    bool hasParallaxResolvedUv,
    float2 parallaxUv,
    float2 parallaxDUdx,
    float2 parallaxDUdy,
    inout MaterialInputs materialInputs)
{
    if (materialInfo.objectSurfaceSamplingMode == 2u && (materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u)
    {
        if (materialInfo.heightMapIndex == 0u)
        {
            return 0.0f;
        }
        MaterialUvSample heightUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_HEIGHT);
        Texture2D<float4> heightTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.heightMapIndex, materialInfo.heightStreamingTextureID))];
        SamplerState heightSampler = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.heightSamplerIndex)];
        return saturate(ObjectReyesSampleAtlasHeightSmooth(heightTexture, heightSampler, heightUv.uv));
    }

    if (!uvBindings.hasHeightSource)
    {
        return 0.0f;
    }

    MaterialUvSample heightUv = ResolveMaterialUvSample(
        uvCache,
        uvBindings,
        MATERIAL_TEXTURE_SLOT_HEIGHT,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    if ((materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u)
    {
        Texture2D<float4> heightTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
        SamplerState heightSampler = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
        return saturate(MaterialSampleTextureGrad(
            heightTexture,
            heightSampler,
            materialInfo.baseColorStreamingTextureID,
            heightUv.uv,
            heightUv.dUVdx,
            heightUv.dUVdy,
            materialInputs).a);
    }

    Texture2D<float4> heightTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.heightMapIndex, materialInfo.heightStreamingTextureID))];
    SamplerState heightSampler = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.heightSamplerIndex)];
    return saturate(DynamicSwizzle(MaterialSampleTextureGrad(
        heightTexture,
        heightSampler,
        materialInfo.heightStreamingTextureID,
        heightUv.uv,
        heightUv.dUVdx,
        heightUv.dUVdy,
        materialInputs), materialInfo.heightChannel));
}

float SampleMaterialGeometricHeightDebug(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    in MaterialEvalInfo materialInfo,
    in uint materialFlags,
    bool hasParallaxResolvedUv,
    float2 parallaxUv,
    float2 parallaxDUdx,
    float2 parallaxDUdy,
    inout MaterialInputs materialInputs)
{
    if (materialInfo.objectSurfaceSamplingMode == 2u && (materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u)
    {
        if (materialInfo.heightMapIndex == 0u)
        {
            return 0.0f;
        }
        MaterialUvSample heightUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_HEIGHT);
        Texture2D<float4> heightTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.heightMapIndex, materialInfo.heightStreamingTextureID))];
        SamplerState heightSampler = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.heightSamplerIndex)];
        return saturate(ObjectReyesSampleAtlasHeightSmooth(heightTexture, heightSampler, heightUv.uv));
    }

    if (!uvBindings.hasHeightSource)
    {
        return 0.0f;
    }

    MaterialUvSample heightUv = ResolveMaterialUvSample(
        uvCache,
        uvBindings,
        MATERIAL_TEXTURE_SLOT_HEIGHT,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
    if ((materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u)
    {
        Texture2D<float4> heightTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
        SamplerState heightSampler = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
        return saturate(MaterialSampleTextureGrad(
            heightTexture,
            heightSampler,
            materialInfo.baseColorStreamingTextureID,
            heightUv.uv,
            heightUv.dUVdx,
            heightUv.dUVdy,
            materialInputs).a);
    }

    Texture2D<float4> heightTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.heightMapIndex, materialInfo.heightStreamingTextureID))];
    SamplerState heightSampler = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.heightSamplerIndex)];
    return saturate(DynamicSwizzle(MaterialSampleTextureGrad(
        heightTexture,
        heightSampler,
        materialInfo.heightStreamingTextureID,
        heightUv.uv,
        heightUv.dUVdx,
        heightUv.dUVdy,
        materialInputs), materialInfo.heightChannel));
}


float3 ObjectSurfaceProjectionNormalOS(uint projection, float3 normalTS, float3 normalOS)
{
    if (projection == 0u)
    {
        const float axisSign = normalOS.x < 0.0f ? -1.0f : 1.0f;
        return normalize(float3(axisSign * normalTS.z, normalTS.x, normalTS.y));
    }
    if (projection == 1u)
    {
        const float axisSign = normalOS.y < 0.0f ? -1.0f : 1.0f;
        return normalize(float3(normalTS.y, axisSign * normalTS.z, normalTS.x));
    }
    const float axisSign = normalOS.z < 0.0f ? -1.0f : 1.0f;
    return normalize(float3(normalTS.x, normalTS.y, axisSign * normalTS.z));
}

float3 ObjectSurfaceSampleTriplanarNormalWSFromTexture(
    Texture2D<float4> tex,
    SamplerState samp,
    uint streamingTextureID,
    uint3 channels,
    uint materialFlags,
    float3 positionOS,
    float3 normalOS,
    float3 dpdxOS,
    float3 dpdyOS,
    float density,
    float3x3 normalMatrix,
    inout MaterialsHostTextureFeedback feedback)
{
    const float3 weights = ObjectSurfaceTriplanarWeights(normalOS);
    float2 xUv;
    float2 xDdx;
    float2 xDdy;
    float2 yUv;
    float2 yDdx;
    float2 yDdy;
    float2 zUv;
    float2 zDdx;
    float2 zDdy;
    ObjectSurfaceProjection(0u, positionOS, dpdxOS, dpdyOS, density, xUv, xDdx, xDdy);
    ObjectSurfaceProjection(1u, positionOS, dpdxOS, dpdyOS, density, yUv, yDdx, yDdy);
    ObjectSurfaceProjection(2u, positionOS, dpdxOS, dpdyOS, density, zUv, zDdx, zDdy);
    MaterialsHostRecordTriplanarAccess(tex, streamingTextureID, xDdx, xDdy, yDdx, yDdy, zDdx, zDdy, feedback);
    float3 blendedNormalOS = ObjectSurfaceProjectionNormalOS(
        0u,
        DecodeMaterialNormalSample(ObjectSurfaceSampleStochastic4NoFeedback(tex, samp, ObjectSurfaceBuildStochasticContext(xUv, xDdx, xDdy)), channels, materialFlags),
        normalOS) * weights.x;
    blendedNormalOS += ObjectSurfaceProjectionNormalOS(
        1u,
        DecodeMaterialNormalSample(ObjectSurfaceSampleStochastic4NoFeedback(tex, samp, ObjectSurfaceBuildStochasticContext(yUv, yDdx, yDdy)), channels, materialFlags),
        normalOS) * weights.y;
    blendedNormalOS += ObjectSurfaceProjectionNormalOS(
        2u,
        DecodeMaterialNormalSample(ObjectSurfaceSampleStochastic4NoFeedback(tex, samp, ObjectSurfaceBuildStochasticContext(zUv, zDdx, zDdy)), channels, materialFlags),
        normalOS) * weights.z;
    blendedNormalOS = normalize(blendedNormalOS);
    return normalize(mul(blendedNormalOS, normalMatrix));
}

// The material's direct descriptor is only the unstreamed fallback: a streamed texture samples the image its streaming
// table row publishes, as ObjectSurfaceSampleTriplanar4 does.
float3 ObjectSurfaceSampleTriplanarNormalWS(
    Texture2D<float4> tex,
    SamplerState samp,
    uint streamingTextureID,
    uint3 channels,
    uint materialFlags,
    float3 positionOS,
    float3 normalOS,
    float3 dpdxOS,
    float3 dpdyOS,
    float density,
    float3x3 normalMatrix,
    inout MaterialsHostTextureFeedback feedback)
{
    if (streamingTextureID != 0u)
    {
        const uint currentImage = MaterialsHostStreamedImage(streamingTextureID);
        if (currentImage != 0xffffffffu)
        {
            Texture2D<float4> currentTexture = ResourceDescriptorHeap[NonUniformResourceIndex(currentImage)];
            return ObjectSurfaceSampleTriplanarNormalWSFromTexture(currentTexture, samp, streamingTextureID, channels, materialFlags,
                positionOS, normalOS, dpdxOS, dpdyOS, density, normalMatrix, feedback);
        }
    }
    return ObjectSurfaceSampleTriplanarNormalWSFromTexture(tex, samp, streamingTextureID, channels, materialFlags,
        positionOS, normalOS, dpdxOS, dpdyOS, density, normalMatrix, feedback);
}

// Whether an object triplanar evaluation samples a texture kind. Specialized material evaluation compiles each kind in or out by
// the material's PSO_* defines. A shader that evaluates any material (path tracing, ray hits) decides by the material's flags
// at run time, as SampleMaterialFromUvCacheRuntimeBody does: compiled only under PSO_*, path traced triplanar materials took
// their factors alone, white where a texture carried the colour (BF-44).
#if defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
#define MATERIAL_TRIPLANAR_SAMPLES(flag) true
#else
#define MATERIAL_TRIPLANAR_SAMPLES(flag) ((materialFlags & (flag)) != 0u)
#endif

void SampleObjectTriplanarStochasticMaterialBody(
    in float3 normalWSBase,
    in float3 normalOS,
    in float3 positionOS,
    in float3 vertexColorMultiplier,
    in float3 dpdxOS,
    in float3 dpdyOS,
    in float3x3 normalMatrix,
    in MaterialInfo materialInfo,
    in uint materialFlags,
    out MaterialInputs ret)
{
    InitializeMaterialSelectedMipDebug(ret);
    MaterialsHostTextureFeedback textureFeedback;
    MaterialsHostInitTextureFeedback(textureFeedback);

    const float density = max(materialInfo.objectSurfaceTexelDensity, 1.0e-6f);
    float4 baseColor = materialInfo.baseColorFactor;

#if defined(PSO_BASE_COLOR_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_BASE_COLOR_TEXTURE))
    {
        Texture2D<float4> baseColorTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
        SamplerState baseColorSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
        baseColor *= ObjectSurfaceSampleTriplanar4(baseColorTexture, baseColorSamplerState, materialInfo.baseColorStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback);
    }
#endif

#if defined(PSO_OPACITY_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_OPACITY_TEXTURE))
    {
        Texture2D<float4> opacityTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.opacityTextureIndex, materialInfo.opacityStreamingTextureID))];
        SamplerState opacitySamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.opacitySamplerIndex)];
        baseColor.a *= ObjectSurfaceSampleTriplanar4(opacityTexture, opacitySamplerState, materialInfo.opacityStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback).a;
    }
#endif

    float metallic = materialInfo.metallicFactor;
#if defined(PSO_METALLIC_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_METALLIC_TEXTURE))
    {
        Texture2D<float4> metallicTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.metallicTextureIndex, materialInfo.metallicStreamingTextureID))];
        SamplerState metallicSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.metallicSamplerIndex)];
        metallic = DynamicSwizzle(
            ObjectSurfaceSampleTriplanar4(metallicTexture, metallicSamplerState, materialInfo.metallicStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback),
            materialInfo.metallicChannel) * materialInfo.metallicFactor;
    }
#endif

    float roughness = materialInfo.roughnessFactor;
#if defined(PSO_ROUGHNESS_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_ROUGHNESS_TEXTURE))
    {
        Texture2D<float4> roughnessTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.roughnessTextureIndex, materialInfo.roughnessStreamingTextureID))];
        SamplerState roughnessSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.roughnessSamplerIndex)];
        roughness = DynamicSwizzle(
            ObjectSurfaceSampleTriplanar4(roughnessTexture, roughnessSamplerState, materialInfo.roughnessStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback),
            materialInfo.roughnessChannel) * materialInfo.roughnessFactor;
    }
#endif

    float3 normalWS = normalWSBase;
#if defined(PSO_NORMAL_MAP) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if ((materialFlags & MATERIAL_NORMAL_MAP) != 0u && (materialFlags & MATERIAL_OBJECT_SPACE_NORMAL_MAP) == 0u)
    {
        Texture2D<float4> normalTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.normalTextureIndex, materialInfo.normalStreamingTextureID))];
        SamplerState normalSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.normalSamplerIndex)];
        normalWS = ObjectSurfaceSampleTriplanarNormalWS(
            normalTexture,
            normalSamplerState,
            materialInfo.normalStreamingTextureID,
            materialInfo.normalChannels,
            materialFlags,
            positionOS,
            normalOS,
            dpdxOS,
            dpdyOS,
            density,
            normalMatrix,
            textureFeedback);
    }
#endif

    float ao = 1.0f;
#if defined(PSO_AO_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_AO_TEXTURE))
    {
        Texture2D<float4> aoTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.aoMapIndex, materialInfo.aoStreamingTextureID))];
        SamplerState aoSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.aoSamplerIndex)];
        ao = DynamicSwizzle(
            ObjectSurfaceSampleTriplanar4(aoTexture, aoSamplerState, materialInfo.aoStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback),
            materialInfo.aoChannel);
    }
#endif

    float3 emissive = materialInfo.emissiveFactor.rgb;
#if defined(PSO_EMISSIVE_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_EMISSIVE_TEXTURE))
    {
        Texture2D<float4> emissiveTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.emissiveTextureIndex, materialInfo.emissiveStreamingTextureID))];
        SamplerState emissiveSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.emissiveSamplerIndex)];
        const float4 emissiveSample = ObjectSurfaceSampleTriplanar4(emissiveTexture, emissiveSamplerState, materialInfo.emissiveStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback);
        emissive = float3(
            DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.x),
            DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.y),
            DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.z)) * materialInfo.emissiveFactor.rgb;
    }
#endif

    const OpenPBRMaterialInfo openPBRMaterialInfo = LoadOpenPBRMaterialInfo(materialInfo);
    OpenPBRSurfaceSample openPBRSurface = ResolveCanonicalOpenPBRSurface(
        materialInfo,
        openPBRMaterialInfo,
        baseColor.rgb * vertexColorMultiplier,
        metallic,
        roughness,
        baseColor.a,
        emissive);
    PopulateLegacyMaterialInputsFromOpenPBRSurface(openPBRSurface, normalWS, ao, ret);
    if ((materialFlags & MATERIAL_PARALLAX) != 0u && (materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u)
    {
        Texture2D<float> heightTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.heightMapIndex, materialInfo.heightStreamingTextureID))];
        SamplerState heightSampler = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.heightSamplerIndex)];
        ret.geometricHeightDebug = saturate(ObjectSurfaceSampleTriplanarHeight(heightTexture, heightSampler, materialInfo.heightStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback));
    }
    ApplyMaterialTextureFeedback(ret, textureFeedback);
    {
        // The glint lattice lies in the dominant axis's projection.
        const float3 a = abs(normalOS);
        const uint projection = a.x >= a.y && a.x >= a.z ? 0u : (a.y >= a.z ? 1u : 2u);
        float2 glintUv;
        float2 glintDdx;
        float2 glintDdy;
        ObjectSurfaceProjection(projection, positionOS, dpdxOS, dpdyOS, density, glintUv, glintDdx, glintDdy);
        ApplyMaterialGlintInfo(materialInfo, glintUv, glintDdx, glintDdy, ret);
    }
}

// Opens texture streaming's feedback scope: one footprint for the material, none per sample.
void SampleObjectTriplanarStochasticMaterial(
    in float3 normalWSBase,
    in float3 normalOS,
    in float3 positionOS,
    in float3 vertexColorMultiplier,
    in float3 dpdxOS,
    in float3 dpdyOS,
    in float3x3 normalMatrix,
    in MaterialInfo materialInfo,
    in uint materialFlags,
    out MaterialInputs ret)
{
    BeginMaterialStreamingFeedbackTriplanar(materialInfo.streamingFeedbackSlot, dpdxOS, dpdyOS, max(materialInfo.objectSurfaceTexelDensity, 1.0e-6f));
    SampleObjectTriplanarStochasticMaterialBody(normalWSBase, normalOS, positionOS, vertexColorMultiplier, dpdxOS, dpdyOS, normalMatrix, materialInfo, materialFlags, ret);
    MaterialsHostLeaveMaterialFeedback();
}

void SampleObjectTriplanarStochasticMaterialBody(
    in float3 normalWSBase,
    in float3 normalOS,
    in float3 positionOS,
    in float3 vertexColorMultiplier,
    in float3 dpdxOS,
    in float3 dpdyOS,
    in float3x3 normalMatrix,
    in MaterialEvalInfo materialInfo,
    in uint materialFlags,
    out MaterialInputs ret)
{
    InitializeMaterialSelectedMipDebug(ret);
    MaterialsHostTextureFeedback textureFeedback;
    MaterialsHostInitTextureFeedback(textureFeedback);

    const float density = max(materialInfo.objectSurfaceTexelDensity, 1.0e-6f);
    float4 baseColor = materialInfo.baseColorFactor;

#if defined(PSO_BASE_COLOR_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_BASE_COLOR_TEXTURE))
    {
        Texture2D<float4> baseColorTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
        SamplerState baseColorSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
        baseColor *= ObjectSurfaceSampleTriplanar4(baseColorTexture, baseColorSamplerState, materialInfo.baseColorStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback);
    }
#endif

#if defined(PSO_OPACITY_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_OPACITY_TEXTURE))
    {
        Texture2D<float4> opacityTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.opacityTextureIndex, materialInfo.opacityStreamingTextureID))];
        SamplerState opacitySamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.opacitySamplerIndex)];
        baseColor.a *= ObjectSurfaceSampleTriplanar4(opacityTexture, opacitySamplerState, materialInfo.opacityStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback).a;
    }
#endif

    float metallic = materialInfo.metallicFactor;
#if defined(PSO_METALLIC_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_METALLIC_TEXTURE))
    {
        Texture2D<float4> metallicTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.metallicTextureIndex, materialInfo.metallicStreamingTextureID))];
        SamplerState metallicSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.metallicSamplerIndex)];
        metallic = DynamicSwizzle(
            ObjectSurfaceSampleTriplanar4(metallicTexture, metallicSamplerState, materialInfo.metallicStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback),
            materialInfo.metallicChannel) * materialInfo.metallicFactor;
    }
#endif

    float roughness = materialInfo.roughnessFactor;
#if defined(PSO_ROUGHNESS_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_ROUGHNESS_TEXTURE))
    {
        Texture2D<float4> roughnessTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.roughnessTextureIndex, materialInfo.roughnessStreamingTextureID))];
        SamplerState roughnessSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.roughnessSamplerIndex)];
        roughness = DynamicSwizzle(
            ObjectSurfaceSampleTriplanar4(roughnessTexture, roughnessSamplerState, materialInfo.roughnessStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback),
            materialInfo.roughnessChannel) * materialInfo.roughnessFactor;
    }
#endif

    float3 normalWS = normalWSBase;
#if defined(PSO_NORMAL_MAP) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if ((materialFlags & MATERIAL_NORMAL_MAP) != 0u && (materialFlags & MATERIAL_OBJECT_SPACE_NORMAL_MAP) == 0u)
    {
        Texture2D<float4> normalTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.normalTextureIndex, materialInfo.normalStreamingTextureID))];
        SamplerState normalSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.normalSamplerIndex)];
        normalWS = ObjectSurfaceSampleTriplanarNormalWS(
            normalTexture,
            normalSamplerState,
            materialInfo.normalStreamingTextureID,
            materialInfo.normalChannels,
            materialFlags,
            positionOS,
            normalOS,
            dpdxOS,
            dpdyOS,
            density,
            normalMatrix,
            textureFeedback);
    }
#endif

    float ao = 1.0f;
#if defined(PSO_AO_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_AO_TEXTURE))
    {
        Texture2D<float4> aoTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.aoMapIndex, materialInfo.aoStreamingTextureID))];
        SamplerState aoSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.aoSamplerIndex)];
        ao = DynamicSwizzle(
            ObjectSurfaceSampleTriplanar4(aoTexture, aoSamplerState, materialInfo.aoStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback),
            materialInfo.aoChannel);
    }
#endif

    float3 emissive = materialInfo.emissiveFactor.rgb;
#if defined(PSO_EMISSIVE_TEXTURE) || !defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
    if (MATERIAL_TRIPLANAR_SAMPLES(MATERIAL_EMISSIVE_TEXTURE))
    {
        Texture2D<float4> emissiveTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.emissiveTextureIndex, materialInfo.emissiveStreamingTextureID))];
        SamplerState emissiveSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.emissiveSamplerIndex)];
        const float4 emissiveSample = ObjectSurfaceSampleTriplanar4(emissiveTexture, emissiveSamplerState, materialInfo.emissiveStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback);
        emissive = float3(
            DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.x),
            DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.y),
            DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.z)) * materialInfo.emissiveFactor.rgb;
    }
#endif

    const OpenPBRMaterialInfo openPBRMaterialInfo = LoadOpenPBRMaterialInfo(materialInfo);
    OpenPBRSurfaceSample openPBRSurface = ResolveCanonicalOpenPBRSurface(
        materialInfo,
        openPBRMaterialInfo,
        baseColor.rgb * vertexColorMultiplier,
        metallic,
        roughness,
        baseColor.a,
        emissive);
    PopulateLegacyMaterialInputsFromOpenPBRSurface(openPBRSurface, normalWS, ao, ret);
    if ((materialFlags & MATERIAL_PARALLAX) != 0u && (materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u)
    {
        Texture2D<float> heightTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.heightMapIndex, materialInfo.heightStreamingTextureID))];
        SamplerState heightSampler = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.heightSamplerIndex)];
        ret.geometricHeightDebug = saturate(ObjectSurfaceSampleTriplanarHeight(heightTexture, heightSampler, materialInfo.heightStreamingTextureID, positionOS, normalOS, dpdxOS, dpdyOS, density, textureFeedback));
    }
    ApplyMaterialTextureFeedback(ret, textureFeedback);
    {
        // The glint lattice lies in the dominant axis's projection.
        const float3 a = abs(normalOS);
        const uint projection = a.x >= a.y && a.x >= a.z ? 0u : (a.y >= a.z ? 1u : 2u);
        float2 glintUv;
        float2 glintDdx;
        float2 glintDdy;
        ObjectSurfaceProjection(projection, positionOS, dpdxOS, dpdyOS, density, glintUv, glintDdx, glintDdy);
        ApplyMaterialGlintInfo(materialInfo, glintUv, glintDdx, glintDdy, ret);
    }
}

// Opens texture streaming's feedback scope: one footprint for the material, none per sample.
void SampleObjectTriplanarStochasticMaterial(
    in float3 normalWSBase,
    in float3 normalOS,
    in float3 positionOS,
    in float3 vertexColorMultiplier,
    in float3 dpdxOS,
    in float3 dpdyOS,
    in float3x3 normalMatrix,
    in MaterialEvalInfo materialInfo,
    in uint materialFlags,
    out MaterialInputs ret)
{
    BeginMaterialStreamingFeedbackTriplanar(materialInfo.streamingFeedbackSlot, dpdxOS, dpdyOS, max(materialInfo.objectSurfaceTexelDensity, 1.0e-6f));
    SampleObjectTriplanarStochasticMaterialBody(normalWSBase, normalOS, positionOS, vertexColorMultiplier, dpdxOS, dpdyOS, normalMatrix, materialInfo, materialFlags, ret);
    MaterialsHostLeaveMaterialFeedback();
}

void SampleMaterialFromUvCacheBody(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    in float3 normalWSBase,
    in float3 posWS,
    in float3 vertexColorMultiplier,
    in MaterialInfo materialInfo,
    in uint materialFlags,
    in float3 dpdx,
    in float3 dpdy,
    out MaterialInputs ret)
{
    InitializeMaterialSelectedMipDebug(ret);

    MaterialUvSample baseColorUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_BASE_COLOR);
    MaterialUvSample opacityUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_OPACITY);
    MaterialUvSample metallicUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_METALLIC);
    MaterialUvSample roughnessUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_ROUGHNESS);
    MaterialUvSample normalUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_NORMAL);
    MaterialUvSample aoUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_AO);
    MaterialUvSample emissiveUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_EMISSIVE);

    float3x3 TBN = (float3x3)0.0f;
    if (uvBindings.hasTbnSource && (materialFlags & MATERIAL_OBJECT_SPACE_NORMAL_MAP) == 0u)
    {
        MaterialUvSample tbnUv = uvCache.samples[uvBindings.tbnCacheIndex];
        TBN = cotangent_frame_from_derivs(normalWSBase.xyz, dpdx, dpdy, tbnUv.dUVdx, tbnUv.dUVdy);
    }

    float2 parallaxUv = float2(0.0f, 0.0f);
    float2 parallaxDUdx = float2(0.0f, 0.0f);
    float2 parallaxDUdy = float2(0.0f, 0.0f);
    bool hasParallaxResolvedUv = false;

#if defined(PSO_PARALLAX)
    if (uvBindings.hasHeightSource && uvBindings.hasTbnSource)
    {
        MaterialUvSample heightUv = uvCache.samples[uvBindings.heightCacheIndex];
        const MaterialsHostFrame materialFrame = MaterialsHostLoadFrame();

        float3 viewDir = normalize(materialFrame.cameraPositionWS - posWS.xyz);

        if (materialFrame.parallaxOcclusionMappingEnabled != 0u)
        {
            if ((materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u)
            {
                Texture2D<float4> parallaxTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
                SamplerState parallaxSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
                parallaxUv = ParallaxOcclusionUv(
                    parallaxTexture,
                    parallaxSamplerState,
                    3u,
                    TBN,
                    heightUv.uv,
                    viewDir,
                    materialInfo.heightMapScale * materialFrame.objectParallaxHeightScale,
                    16u,
                    heightUv.dUVdx,
                    heightUv.dUVdy);
            }
            else
            {
                Texture2D<float4> parallaxTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.heightMapIndex, materialInfo.heightStreamingTextureID))];
                SamplerState parallaxSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.heightSamplerIndex)];
                parallaxUv = ParallaxOcclusionUv(
                    parallaxTexture,
                    parallaxSamplerState,
                    0u,
                    TBN,
                    heightUv.uv,
                    viewDir,
                    materialInfo.heightMapScale * materialFrame.objectParallaxHeightScale,
                    16u,
                    heightUv.dUVdx,
                    heightUv.dUVdy);
            }

            parallaxDUdx = heightUv.dUVdx;
            parallaxDUdy = heightUv.dUVdy;
            hasParallaxResolvedUv = true;
            ret.parallaxApplied = 1u;
        }
    }
#endif

    float4 baseColor = materialInfo.baseColorFactor;

#if defined(PSO_BASE_COLOR_TEXTURE)
    Texture2D<float4> baseColorTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
    SamplerState baseColorSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
    float2 baseColorSampleUv = baseColorUv.uv;
    float2 baseColorDUdx = baseColorUv.dUVdx;
    float2 baseColorDUdy = baseColorUv.dUVdy;
    if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_BASE_COLOR] == uvBindings.heightCacheIndex)
    {
        baseColorSampleUv = parallaxUv;
        baseColorDUdx = parallaxDUdx;
        baseColorDUdy = parallaxDUdy;
    }
    float4 sampledColor = MaterialSampleTextureGrad(baseColorTexture, baseColorSamplerState, materialInfo.baseColorStreamingTextureID, baseColorSampleUv, baseColorDUdx, baseColorDUdy, ret);
    baseColor *= sampledColor;
#endif

#if defined(PSO_OPACITY_TEXTURE)
    Texture2D<float4> opacityTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.opacityTextureIndex, materialInfo.opacityStreamingTextureID))];
    SamplerState opacitySamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.opacitySamplerIndex)];
    float2 opacitySampleUv = opacityUv.uv;
    float2 opacityDUdx = opacityUv.dUVdx;
    float2 opacityDUdy = opacityUv.dUVdy;
    if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_OPACITY] == uvBindings.heightCacheIndex)
    {
        opacitySampleUv = parallaxUv;
        opacityDUdx = parallaxDUdx;
        opacityDUdy = parallaxDUdy;
    }
    float4 opacitySample = MaterialSampleTextureGrad(opacityTexture, opacitySamplerState, materialInfo.opacityStreamingTextureID, opacitySampleUv, opacityDUdx, opacityDUdy, ret);
    baseColor.a *= opacitySample.a;
#endif

    float metallic = materialInfo.metallicFactor;
    float roughness = materialInfo.roughnessFactor;

#if defined(PSO_METALLIC_TEXTURE)
    Texture2D<float4> metallicTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.metallicTextureIndex, materialInfo.metallicStreamingTextureID))];
    SamplerState metallicSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.metallicSamplerIndex)];

    float2 metallicSampleUv = metallicUv.uv;
    float2 metallicDUdx = metallicUv.dUVdx;
    float2 metallicDUdy = metallicUv.dUVdy;
    if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_METALLIC] == uvBindings.heightCacheIndex)
    {
        metallicSampleUv = parallaxUv;
        metallicDUdx = parallaxDUdx;
        metallicDUdy = parallaxDUdy;
    }

    float4 metallicSample = MaterialSampleTextureGrad(metallicTexture, metallicSamplerState, materialInfo.metallicStreamingTextureID, metallicSampleUv, metallicDUdx, metallicDUdy, ret);
    metallic = DynamicSwizzle(metallicSample, materialInfo.metallicChannel) * materialInfo.metallicFactor;
#endif

#if defined(PSO_ROUGHNESS_TEXTURE)
    Texture2D<float4> roughnessTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.roughnessTextureIndex, materialInfo.roughnessStreamingTextureID))];
    SamplerState roughnessSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.roughnessSamplerIndex)];

    float2 roughnessSampleUv = roughnessUv.uv;
    float2 roughnessDUdx = roughnessUv.dUVdx;
    float2 roughnessDUdy = roughnessUv.dUVdy;
    if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_ROUGHNESS] == uvBindings.heightCacheIndex)
    {
        roughnessSampleUv = parallaxUv;
        roughnessDUdx = parallaxDUdx;
        roughnessDUdy = parallaxDUdy;
    }

    float4 roughnessSample = MaterialSampleTextureGrad(roughnessTexture, roughnessSamplerState, materialInfo.roughnessStreamingTextureID, roughnessSampleUv, roughnessDUdx, roughnessDUdy, ret);
    roughness = DynamicSwizzle(roughnessSample, materialInfo.roughnessChannel) * materialInfo.roughnessFactor;
#endif

    float3 normalWS = normalWSBase;

#if defined(PSO_NORMAL_MAP)
    if (uvBindings.hasTbnSource && (materialFlags & MATERIAL_OBJECT_SPACE_NORMAL_MAP) == 0u)
    {
        Texture2D<float4> normalTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.normalTextureIndex, materialInfo.normalStreamingTextureID))];
        SamplerState normalSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.normalSamplerIndex)];
        float2 normalSampleUv = normalUv.uv;
        float2 normalDUdx = normalUv.dUVdx;
        float2 normalDUdy = normalUv.dUVdy;
        if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_NORMAL] == uvBindings.heightCacheIndex)
        {
            normalSampleUv = parallaxUv;
            normalDUdx = parallaxDUdx;
            normalDUdy = parallaxDUdy;
        }

        float4 textureNormal = MaterialSampleTextureGrad(normalTexture, normalSamplerState, materialInfo.normalStreamingTextureID, normalSampleUv, normalDUdx, normalDUdy, ret);
        float3 tangentSpaceNormal = DecodeMaterialNormalSample(textureNormal, materialInfo.normalChannels, materialFlags);

        normalWS = normalize(mul(tangentSpaceNormal, TBN));
    }
#endif

    float ao = 1.0f;
#if defined(PSO_AO_TEXTURE)
    Texture2D<float4> aoTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.aoMapIndex, materialInfo.aoStreamingTextureID))];
    SamplerState aoSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.aoSamplerIndex)];
    float2 aoSampleUv = aoUv.uv;
    float2 aoDUdx = aoUv.dUVdx;
    float2 aoDUdy = aoUv.dUVdy;
    if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_AO] == uvBindings.heightCacheIndex)
    {
        aoSampleUv = parallaxUv;
        aoDUdx = parallaxDUdx;
        aoDUdy = parallaxDUdy;
    }
    float4 aoSample = MaterialSampleTextureGrad(aoTexture, aoSamplerState, materialInfo.aoStreamingTextureID, aoSampleUv, aoDUdx, aoDUdy, ret);
    ao = DynamicSwizzle(aoSample, materialInfo.aoChannel);
#endif

    float3 emissive = materialInfo.emissiveFactor.rgb;
#if defined(PSO_EMISSIVE_TEXTURE)
    Texture2D<float4> emissiveTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.emissiveTextureIndex, materialInfo.emissiveStreamingTextureID))];
    SamplerState emissiveSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.emissiveSamplerIndex)];
    float2 emissiveSampleUv = emissiveUv.uv;
    float2 emissiveDUdx = emissiveUv.dUVdx;
    float2 emissiveDUdy = emissiveUv.dUVdy;
    if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_EMISSIVE] == uvBindings.heightCacheIndex)
    {
        emissiveSampleUv = parallaxUv;
        emissiveDUdx = parallaxDUdx;
        emissiveDUdy = parallaxDUdy;
    }
    float4 emissiveSample = MaterialSampleTextureGrad(emissiveTexture, emissiveSamplerState, materialInfo.emissiveStreamingTextureID, emissiveSampleUv, emissiveDUdx, emissiveDUdy, ret);
    emissive = float3(
        DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.x),
        DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.y),
        DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.z)) * materialInfo.emissiveFactor.rgb;
#endif

    const OpenPBRMaterialInfo openPBRMaterialInfo = LoadOpenPBRMaterialInfo(materialInfo);
    OpenPBRSurfaceSample openPBRSurface = ResolveCanonicalOpenPBRSurface(
        materialInfo,
        openPBRMaterialInfo,
        baseColor.rgb * vertexColorMultiplier,
        metallic,
        roughness,
        baseColor.a,
        emissive);
#if defined(PSO_OPENPBR_COAT_TEXTURES) || defined(PSO_OPENPBR_FUZZ_TEXTURES)
    ApplyOpenPBRTextureSamplingSpecialized(
        uvCache,
        uvBindings,
        hasParallaxResolvedUv,
        materialInfo.heightUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy,
        openPBRMaterialInfo,
        openPBRSurface,
        ret);
#endif
    PopulateLegacyMaterialInputsFromOpenPBRSurface(openPBRSurface, normalWS, ao, ret);
    if (MaterialsHostDebugView() == MATERIALS_DEBUG_VIEW_GEOMETRIC_HEIGHT)
    {
        ret.geometricHeightDebug = SampleMaterialGeometricHeightDebug(
            uvCache,
            uvBindings,
            materialInfo,
            materialFlags,
            hasParallaxResolvedUv,
            parallaxUv,
            parallaxDUdx,
            parallaxDUdy,
            ret);
    }
    {
        const MaterialUvSample glintUv = GetGlintUvSample(uvCache, uvBindings);
        ApplyMaterialGlintInfo(materialInfo, glintUv.uv, glintUv.dUVdx, glintUv.dUVdy, ret);
    }
}

// Opens texture streaming's feedback scope: one footprint for the material, none per sample.
void SampleMaterialFromUvCache(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    in float3 normalWSBase,
    in float3 posWS,
    in float3 vertexColorMultiplier,
    in MaterialInfo materialInfo,
    in uint materialFlags,
    in float3 dpdx,
    in float3 dpdy,
    out MaterialInputs ret)
{
    BeginMaterialStreamingFeedback(materialInfo.streamingFeedbackSlot, uvCache);
    SampleMaterialFromUvCacheBody(uvCache, uvBindings, normalWSBase, posWS, vertexColorMultiplier, materialInfo, materialFlags, dpdx, dpdy, ret);
    MaterialsHostLeaveMaterialFeedback();
}

// A material evaluation texture whose descriptor ResolveMaterialTextureDescriptor already resolved (the streamed image when
// there is one). Inside the material's streaming feedback scope a sample records nothing, so in color-only evaluation it is a
// plain sample; SampleMaterialTexture2DGrad read the streaming row again and compiled a second sample for the same image.
// Debug outputs keep it, for the selected-mip view.
float4 SampleResolvedMaterialTexture2DGrad(Texture2D<float4> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx,
    float2 dUVdy, inout MaterialsHostTextureFeedback feedback)
{
#if defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
    return MaterialSample2DGrad(tex, samp, uv, dUVdx, dUVdy);
#else
    return MaterialSampleTextureGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy, feedback);
#endif
}

void SampleMaterialEvalFromUvCacheBody(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    in float3 normalWSBase,
    in float3 posWS,
    in float3 vertexColorMultiplier,
    in MaterialEvalInfo materialInfo,
    in uint materialFlags,
    in float3 dpdx,
    in float3 dpdy,
    out MaterialInputs ret)
{
    InitializeMaterialSelectedMipDebug(ret);
    MaterialsHostTextureFeedback textureFeedback;
    MaterialsHostInitTextureFeedback(textureFeedback);

    float2 parallaxUv = float2(0.0f, 0.0f);
    float2 parallaxDUdx = float2(0.0f, 0.0f);
    float2 parallaxDUdy = float2(0.0f, 0.0f);
    bool hasParallaxResolvedUv = false;

#if defined(PSO_PARALLAX)
    if (uvBindings.hasHeightSource && uvBindings.hasTbnSource)
    {
        const MaterialsHostFrame materialFrame = MaterialsHostLoadFrame();
        if (materialFrame.parallaxOcclusionMappingEnabled != 0u)
        {
            const float3 cameraDelta =
                materialFrame.cameraPositionWS -
                posWS;
            const float fadeStart = max(materialFrame.heightFadeStartDistance, 0.0f);
            const float fadeEnd = max(materialFrame.heightFadeEndDistance, 0.0f);
            const float distanceSquared = dot(cameraDelta, cameraDelta);
            const bool usesDistanceFade = fadeEnd > fadeStart;
            const bool insideParallaxRange =
                !usesDistanceFade || distanceSquared < fadeEnd * fadeEnd;
            if (insideParallaxRange)
            {
            const float viewDistance = sqrt(max(distanceSquared, 1.0e-10f));
            const float parallaxFade = usesDistanceFade
                ? 1.0f - smoothstep(fadeStart, fadeEnd, viewDistance)
                : 1.0f;
            const float3 viewDir = cameraDelta / viewDistance;
            const float3x3 parallaxTBN = BuildMaterialTBN(
                uvCache, uvBindings, normalWSBase, dpdx, dpdy);
            const MaterialUvSample heightUv = GetBoundUvSample(
                uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_HEIGHT);
            const float parallaxHeightScale =
                materialInfo.heightMapScale *
                materialFrame.objectParallaxHeightScale *
                parallaxFade;
            const uint parallaxStepCount = max(
                4u,
                (uint)ceil(16.0f * parallaxFade));
            if ((materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u)
            {
                Texture2D<float4> parallaxTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_BASE_COLOR, materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
                SamplerState parallaxSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
                parallaxUv = ParallaxOcclusionUv(
                    parallaxTexture,
                    parallaxSamplerState,
                    3u,
                    parallaxTBN,
                    heightUv.uv,
                    viewDir,
                    parallaxHeightScale,
                    parallaxStepCount,
                    heightUv.dUVdx,
                    heightUv.dUVdy);
            }
            else
            {
                Texture2D<float4> parallaxTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_HEIGHT, materialInfo.heightMapIndex, materialInfo.heightStreamingTextureID))];
                SamplerState parallaxSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.heightSamplerIndex)];
                parallaxUv = ParallaxOcclusionUv(
                    parallaxTexture,
                    parallaxSamplerState,
                    0u,
                    parallaxTBN,
                    heightUv.uv,
                    viewDir,
                    parallaxHeightScale,
                    parallaxStepCount,
                    heightUv.dUVdx,
                    heightUv.dUVdy);
            }

            parallaxDUdx = heightUv.dUVdx;
            parallaxDUdy = heightUv.dUVdy;
            hasParallaxResolvedUv = true;
            ret.parallaxApplied = 1u;
            }
        }
    }
#endif

    float4 baseColor = materialInfo.baseColorFactor;

#if defined(PSO_BASE_COLOR_TEXTURE)
    Texture2D<float4> baseColorTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_BASE_COLOR, materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
    SamplerState baseColorSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
#if defined(PSO_PARALLAX)
    const MaterialUvSample baseColorUv = ResolveMaterialUvSample(
        uvCache,
        uvBindings,
        MATERIAL_TEXTURE_SLOT_BASE_COLOR,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
#else
    const MaterialUvSample baseColorUv = ResolveMaterialUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_BASE_COLOR);
#endif
    float4 sampledColor = SampleResolvedMaterialTexture2DGrad(baseColorTexture, baseColorSamplerState, materialInfo.baseColorStreamingTextureID, baseColorUv.uv, baseColorUv.dUVdx, baseColorUv.dUVdy, textureFeedback);
    baseColor *= sampledColor;
#endif

#if defined(PSO_OPACITY_TEXTURE)
    Texture2D<float4> opacityTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_OPACITY, materialInfo.opacityTextureIndex, materialInfo.opacityStreamingTextureID))];
    SamplerState opacitySamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.opacitySamplerIndex)];
#if defined(PSO_PARALLAX)
    const MaterialUvSample opacityUv = ResolveMaterialUvSample(
        uvCache,
        uvBindings,
        MATERIAL_TEXTURE_SLOT_OPACITY,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
#else
    const MaterialUvSample opacityUv = ResolveMaterialUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_OPACITY);
#endif
    float4 opacitySample = SampleResolvedMaterialTexture2DGrad(opacityTexture, opacitySamplerState, materialInfo.opacityStreamingTextureID, opacityUv.uv, opacityUv.dUVdx, opacityUv.dUVdy, textureFeedback);
    baseColor.a *= opacitySample.a;
#endif

    float metallic = materialInfo.metallicFactor;
    float roughness = materialInfo.roughnessFactor;

#if defined(PSO_METALLIC_TEXTURE)
    Texture2D<float4> metallicTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_METALLIC, materialInfo.metallicTextureIndex, materialInfo.metallicStreamingTextureID))];
    SamplerState metallicSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.metallicSamplerIndex)];
#if defined(PSO_PARALLAX)
    const MaterialUvSample metallicUv = ResolveMaterialUvSample(
        uvCache,
        uvBindings,
        MATERIAL_TEXTURE_SLOT_METALLIC,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
#else
    const MaterialUvSample metallicUv = ResolveMaterialUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_METALLIC);
#endif
    float4 metallicSample = SampleResolvedMaterialTexture2DGrad(metallicTexture, metallicSamplerState, materialInfo.metallicStreamingTextureID, metallicUv.uv, metallicUv.dUVdx, metallicUv.dUVdy, textureFeedback);
    metallic = DynamicSwizzle(metallicSample, materialInfo.metallicChannel) * materialInfo.metallicFactor;
#endif

#if defined(PSO_ROUGHNESS_TEXTURE)
    Texture2D<float4> roughnessTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_ROUGHNESS, materialInfo.roughnessTextureIndex, materialInfo.roughnessStreamingTextureID))];
    SamplerState roughnessSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.roughnessSamplerIndex)];
#if defined(PSO_PARALLAX)
    const MaterialUvSample roughnessUv = ResolveMaterialUvSample(
        uvCache,
        uvBindings,
        MATERIAL_TEXTURE_SLOT_ROUGHNESS,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
#else
    const MaterialUvSample roughnessUv = ResolveMaterialUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_ROUGHNESS);
#endif
    float4 roughnessSample = SampleResolvedMaterialTexture2DGrad(roughnessTexture, roughnessSamplerState, materialInfo.roughnessStreamingTextureID, roughnessUv.uv, roughnessUv.dUVdx, roughnessUv.dUVdy, textureFeedback);
    roughness = DynamicSwizzle(roughnessSample, materialInfo.roughnessChannel) * materialInfo.roughnessFactor;
#endif

    float3 normalWS = normalWSBase;

#if defined(PSO_NORMAL_MAP)
    if (uvBindings.hasTbnSource && !MaterialUsesObjectSpaceNormalMap(materialFlags))
    {
        const float3x3 normalTBN = BuildMaterialTBN(uvCache, uvBindings, normalWSBase, dpdx, dpdy);
        Texture2D<float4> normalTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_NORMAL, materialInfo.normalTextureIndex, materialInfo.normalStreamingTextureID))];
        SamplerState normalSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.normalSamplerIndex)];
#if defined(PSO_PARALLAX)
        const MaterialUvSample normalUv = ResolveMaterialUvSample(
            uvCache,
            uvBindings,
            MATERIAL_TEXTURE_SLOT_NORMAL,
            hasParallaxResolvedUv,
            parallaxUv,
            parallaxDUdx,
            parallaxDUdy);
#else
        const MaterialUvSample normalUv = ResolveMaterialUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_NORMAL);
#endif
        float4 textureNormal = SampleResolvedMaterialTexture2DGrad(normalTexture, normalSamplerState, materialInfo.normalStreamingTextureID, normalUv.uv, normalUv.dUVdx, normalUv.dUVdy, textureFeedback);
        float3 tangentSpaceNormal = DecodeMaterialNormalSample(textureNormal, materialInfo.normalChannels, materialFlags);

        normalWS = normalize(mul(tangentSpaceNormal, normalTBN));
    }
#endif

    float ao = 1.0f;
#if defined(PSO_AO_TEXTURE)
    Texture2D<float4> aoTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_AO, materialInfo.aoMapIndex, materialInfo.aoStreamingTextureID))];
    SamplerState aoSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.aoSamplerIndex)];
#if defined(PSO_PARALLAX)
    const MaterialUvSample aoUv = ResolveMaterialUvSample(
        uvCache,
        uvBindings,
        MATERIAL_TEXTURE_SLOT_AO,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
#else
    const MaterialUvSample aoUv = ResolveMaterialUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_AO);
#endif
    float4 aoSample = SampleResolvedMaterialTexture2DGrad(aoTexture, aoSamplerState, materialInfo.aoStreamingTextureID, aoUv.uv, aoUv.dUVdx, aoUv.dUVdy, textureFeedback);
    ao = DynamicSwizzle(aoSample, materialInfo.aoChannel);
#endif

    float3 emissive = materialInfo.emissiveFactor.rgb;
#if defined(PSO_EMISSIVE_TEXTURE)
    Texture2D<float4> emissiveTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_EMISSIVE, materialInfo.emissiveTextureIndex, materialInfo.emissiveStreamingTextureID))];
    SamplerState emissiveSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.emissiveSamplerIndex)];
#if defined(PSO_PARALLAX)
    const MaterialUvSample emissiveUv = ResolveMaterialUvSample(
        uvCache,
        uvBindings,
        MATERIAL_TEXTURE_SLOT_EMISSIVE,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy);
#else
    const MaterialUvSample emissiveUv = ResolveMaterialUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_EMISSIVE);
#endif
    float4 emissiveSample = SampleResolvedMaterialTexture2DGrad(emissiveTexture, emissiveSamplerState, materialInfo.emissiveStreamingTextureID, emissiveUv.uv, emissiveUv.dUVdx, emissiveUv.dUVdy, textureFeedback);
    emissive = float3(
        DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.x),
        DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.y),
        DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.z)) * materialInfo.emissiveFactor.rgb;
#endif

    const OpenPBRMaterialInfo openPBRMaterialInfo = LoadOpenPBRMaterialInfo(materialInfo.openPBRMaterialDataIndex);
    OpenPBRSurfaceSample openPBRSurface = ResolveCanonicalOpenPBRSurface(
        materialInfo,
        openPBRMaterialInfo,
        baseColor.rgb * vertexColorMultiplier,
        metallic,
        roughness,
        baseColor.a,
        emissive);
#if defined(PSO_OPENPBR_COAT_TEXTURES) || defined(PSO_OPENPBR_FUZZ_TEXTURES)
    ApplyOpenPBRTextureSampling(
        uvCache,
        uvBindings,
        hasParallaxResolvedUv,
        materialInfo.heightUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy,
        openPBRMaterialInfo,
        openPBRSurface,
        ret);
#endif
    PopulateLegacyMaterialInputsFromOpenPBRSurface(openPBRSurface, normalWS, ao, ret);
    ApplyMaterialTextureFeedback(ret, textureFeedback);
    ret.geometricHeightDebug = SampleMaterialGeometricHeightDebug(
        uvCache,
        uvBindings,
        materialInfo,
        materialFlags,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy,
        ret);
    {
        const MaterialUvSample glintUv = GetGlintUvSample(uvCache, uvBindings);
        ApplyMaterialGlintInfo(materialInfo, glintUv.uv, glintUv.dUVdx, glintUv.dUVdy, ret);
    }
}

// Opens texture streaming's feedback scope: one footprint for the material, none per sample.
void SampleMaterialEvalFromUvCache(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    in float3 normalWSBase,
    in float3 posWS,
    in float3 vertexColorMultiplier,
    in MaterialEvalInfo materialInfo,
    in uint materialFlags,
    in float3 dpdx,
    in float3 dpdy,
    out MaterialInputs ret)
{
    BeginMaterialStreamingFeedback(materialInfo.streamingFeedbackSlot, uvCache);
    SampleMaterialEvalFromUvCacheBody(uvCache, uvBindings, normalWSBase, posWS, vertexColorMultiplier, materialInfo, materialFlags, dpdx, dpdy, ret);
    MaterialsHostLeaveMaterialFeedback();
}

void SampleMaterialFromUvCacheRuntimeBody(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    in float3 normalWSBase,
    in float3 posWS,
    in float3 vertexColorMultiplier,
    in MaterialInfo materialInfo,
    in uint materialFlags,
    in float3 dpdx,
    in float3 dpdy,
    out MaterialInputs ret)
{
    InitializeMaterialSelectedMipDebug(ret);

    float3x3 TBN = (float3x3)0.0f;
    if (uvBindings.hasTbnSource)
    {
        MaterialUvSample tbnUv = uvCache.samples[uvBindings.tbnCacheIndex];
        TBN = cotangent_frame_from_derivs(normalWSBase.xyz, dpdx, dpdy, tbnUv.dUVdx, tbnUv.dUVdy);
    }

    float2 parallaxUv = float2(0.0f, 0.0f);
    float2 parallaxDUdx = float2(0.0f, 0.0f);
    float2 parallaxDUdy = float2(0.0f, 0.0f);
    bool hasParallaxResolvedUv = false;

    if ((materialFlags & MATERIAL_PARALLAX) != 0u && uvBindings.hasHeightSource && uvBindings.hasTbnSource)
    {
        MaterialUvSample heightUv = uvCache.samples[uvBindings.heightCacheIndex];
        const MaterialsHostFrame materialFrame = MaterialsHostLoadFrame();

        float3 viewDir = normalize(materialFrame.cameraPositionWS - posWS);

        if (materialFrame.parallaxOcclusionMappingEnabled != 0u)
        {
            if ((materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u)
            {
                Texture2D<float4> parallaxTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
                SamplerState parallaxSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
                parallaxUv = ParallaxOcclusionUv(
                    parallaxTexture,
                    parallaxSamplerState,
                    3u,
                    TBN,
                    heightUv.uv,
                    viewDir,
                    materialInfo.heightMapScale * materialFrame.objectParallaxHeightScale,
                    16u,
                    heightUv.dUVdx,
                    heightUv.dUVdy);
            }
            else
            {
                Texture2D<float4> parallaxTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.heightMapIndex, materialInfo.heightStreamingTextureID))];
                SamplerState parallaxSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.heightSamplerIndex)];
                parallaxUv = ParallaxOcclusionUv(
                    parallaxTexture,
                    parallaxSamplerState,
                    0u,
                    TBN,
                    heightUv.uv,
                    viewDir,
                    materialInfo.heightMapScale * materialFrame.objectParallaxHeightScale,
                    16u,
                    heightUv.dUVdx,
                    heightUv.dUVdy);
            }

            parallaxDUdx = heightUv.dUVdx;
            parallaxDUdy = heightUv.dUVdy;
            hasParallaxResolvedUv = true;
            ret.parallaxApplied = 1u;
        }
    }

    float4 baseColor = materialInfo.baseColorFactor;

    if ((materialFlags & MATERIAL_BASE_COLOR_TEXTURE) != 0u)
    {
        const MaterialUvSample baseColorUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_BASE_COLOR);
        Texture2D<float4> baseColorTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID))];
        SamplerState baseColorSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
        float2 baseColorSampleUv = baseColorUv.uv;
        float2 baseColorDUdx = baseColorUv.dUVdx;
        float2 baseColorDUdy = baseColorUv.dUVdy;
        if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_BASE_COLOR] == uvBindings.heightCacheIndex)
        {
            baseColorSampleUv = parallaxUv;
            baseColorDUdx = parallaxDUdx;
            baseColorDUdy = parallaxDUdy;
        }
        float4 sampledColor = MaterialSampleTextureGrad(baseColorTexture, baseColorSamplerState, materialInfo.baseColorStreamingTextureID, baseColorSampleUv, baseColorDUdx, baseColorDUdy, ret);
        baseColor *= sampledColor;
    }

    if ((materialFlags & MATERIAL_OPACITY_TEXTURE) != 0u)
    {
        const MaterialUvSample opacityUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_OPACITY);
        Texture2D<float4> opacityTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.opacityTextureIndex, materialInfo.opacityStreamingTextureID))];
        SamplerState opacitySamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.opacitySamplerIndex)];
        float2 opacitySampleUv = opacityUv.uv;
        float2 opacityDUdx = opacityUv.dUVdx;
        float2 opacityDUdy = opacityUv.dUVdy;
        if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_OPACITY] == uvBindings.heightCacheIndex)
        {
            opacitySampleUv = parallaxUv;
            opacityDUdx = parallaxDUdx;
            opacityDUdy = parallaxDUdy;
        }
        float4 opacitySample = MaterialSampleTextureGrad(opacityTexture, opacitySamplerState, materialInfo.opacityStreamingTextureID, opacitySampleUv, opacityDUdx, opacityDUdy, ret);
        baseColor.a *= opacitySample.a;
    }

    float metallic = materialInfo.metallicFactor;
    float roughness = materialInfo.roughnessFactor;
    if ((materialFlags & MATERIAL_METALLIC_TEXTURE) != 0u)
    {
        const MaterialUvSample metallicUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_METALLIC);
        Texture2D<float4> metallicTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.metallicTextureIndex, materialInfo.metallicStreamingTextureID))];
        SamplerState metallicSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.metallicSamplerIndex)];

        float2 metallicSampleUv = metallicUv.uv;
        float2 metallicDUdx = metallicUv.dUVdx;
        float2 metallicDUdy = metallicUv.dUVdy;
        if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_METALLIC] == uvBindings.heightCacheIndex)
        {
            metallicSampleUv = parallaxUv;
            metallicDUdx = parallaxDUdx;
            metallicDUdy = parallaxDUdy;
        }

        float4 metallicSample = MaterialSampleTextureGrad(metallicTexture, metallicSamplerState, materialInfo.metallicStreamingTextureID, metallicSampleUv, metallicDUdx, metallicDUdy, ret);
        metallic = DynamicSwizzle(metallicSample, materialInfo.metallicChannel) * materialInfo.metallicFactor;
    }

    if ((materialFlags & MATERIAL_ROUGHNESS_TEXTURE) != 0u)
    {
        const MaterialUvSample roughnessUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_ROUGHNESS);
        Texture2D<float4> roughnessTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.roughnessTextureIndex, materialInfo.roughnessStreamingTextureID))];
        SamplerState roughnessSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.roughnessSamplerIndex)];

        float2 roughnessSampleUv = roughnessUv.uv;
        float2 roughnessDUdx = roughnessUv.dUVdx;
        float2 roughnessDUdy = roughnessUv.dUVdy;
        if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_ROUGHNESS] == uvBindings.heightCacheIndex)
        {
            roughnessSampleUv = parallaxUv;
            roughnessDUdx = parallaxDUdx;
            roughnessDUdy = parallaxDUdy;
        }

        float4 roughnessSample = MaterialSampleTextureGrad(roughnessTexture, roughnessSamplerState, materialInfo.roughnessStreamingTextureID, roughnessSampleUv, roughnessDUdx, roughnessDUdy, ret);
        roughness = DynamicSwizzle(roughnessSample, materialInfo.roughnessChannel) * materialInfo.roughnessFactor;
    }

    float3 normalWS = normalWSBase;
    if ((materialFlags & MATERIAL_NORMAL_MAP) != 0u && uvBindings.hasTbnSource &&
        (materialFlags & MATERIAL_OBJECT_SPACE_NORMAL_MAP) == 0u)
    {
        const MaterialUvSample normalUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_NORMAL);
        Texture2D<float4> normalTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.normalTextureIndex, materialInfo.normalStreamingTextureID))];
        SamplerState normalSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.normalSamplerIndex)];
        float2 normalSampleUv = normalUv.uv;
        float2 normalDUdx = normalUv.dUVdx;
        float2 normalDUdy = normalUv.dUVdy;
        if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_NORMAL] == uvBindings.heightCacheIndex)
        {
            normalSampleUv = parallaxUv;
            normalDUdx = parallaxDUdx;
            normalDUdy = parallaxDUdy;
        }

        float4 textureNormal = MaterialSampleTextureGrad(normalTexture, normalSamplerState, materialInfo.normalStreamingTextureID, normalSampleUv, normalDUdx, normalDUdy, ret);
        float3 tangentSpaceNormal = DecodeMaterialNormalSample(textureNormal, materialInfo.normalChannels, materialFlags);

        normalWS = normalize(mul(tangentSpaceNormal, TBN));
    }

    float ao = 1.0f;
    if ((materialFlags & MATERIAL_AO_TEXTURE) != 0u)
    {
        const MaterialUvSample aoUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_AO);
        Texture2D<float4> aoTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.aoMapIndex, materialInfo.aoStreamingTextureID))];
        SamplerState aoSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.aoSamplerIndex)];
        float2 aoSampleUv = aoUv.uv;
        float2 aoDUdx = aoUv.dUVdx;
        float2 aoDUdy = aoUv.dUVdy;
        if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_AO] == uvBindings.heightCacheIndex)
        {
            aoSampleUv = parallaxUv;
            aoDUdx = parallaxDUdx;
            aoDUdy = parallaxDUdy;
        }
        float4 aoSample = MaterialSampleTextureGrad(aoTexture, aoSamplerState, materialInfo.aoStreamingTextureID, aoSampleUv, aoDUdx, aoDUdy, ret);
        ao = DynamicSwizzle(aoSample, materialInfo.aoChannel);
    }

    float3 emissive = materialInfo.emissiveFactor.rgb;
    if ((materialFlags & MATERIAL_EMISSIVE_TEXTURE) != 0u)
    {
        const MaterialUvSample emissiveUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_EMISSIVE);
        Texture2D<float4> emissiveTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.emissiveTextureIndex, materialInfo.emissiveStreamingTextureID))];
        SamplerState emissiveSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.emissiveSamplerIndex)];
        float2 emissiveSampleUv = emissiveUv.uv;
        float2 emissiveDUdx = emissiveUv.dUVdx;
        float2 emissiveDUdy = emissiveUv.dUVdy;
        if (hasParallaxResolvedUv && uvBindings.cacheIndexBySlot[MATERIAL_TEXTURE_SLOT_EMISSIVE] == uvBindings.heightCacheIndex)
        {
            emissiveSampleUv = parallaxUv;
            emissiveDUdx = parallaxDUdx;
            emissiveDUdy = parallaxDUdy;
        }
        float4 emissiveSample = MaterialSampleTextureGrad(emissiveTexture, emissiveSamplerState, materialInfo.emissiveStreamingTextureID, emissiveSampleUv, emissiveDUdx, emissiveDUdy, ret);
        emissive = float3(
            DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.x),
            DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.y),
            DynamicSwizzle(emissiveSample, materialInfo.emissiveChannels.z)) * materialInfo.emissiveFactor.rgb;
    }

    const OpenPBRMaterialInfo openPBRMaterialInfo = LoadOpenPBRMaterialInfo(materialInfo);
    OpenPBRSurfaceSample openPBRSurface = ResolveCanonicalOpenPBRSurface(
        materialInfo,
        openPBRMaterialInfo,
        baseColor.rgb * vertexColorMultiplier,
        metallic,
        roughness,
        baseColor.a,
        emissive);
#if defined(PSO_OPENPBR_COAT_TEXTURES) || defined(PSO_OPENPBR_FUZZ_TEXTURES)
    ApplyOpenPBRTextureSampling(
        uvCache,
        uvBindings,
        hasParallaxResolvedUv,
        materialInfo.heightUvSetIndex,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy,
        openPBRMaterialInfo,
        openPBRSurface,
        ret);
#endif
    PopulateLegacyMaterialInputsFromOpenPBRSurface(openPBRSurface, normalWS, ao, ret);
    // This sample is what requests height maps from streaming; where the host's samples feed no streaming (a path tracer past
    // its primary hit) nothing else would read it.
    if (MaterialsHostSamplesFeedStreaming())
    ret.geometricHeightDebug = SampleMaterialGeometricHeightDebug(
        uvCache,
        uvBindings,
        materialInfo,
        materialFlags,
        hasParallaxResolvedUv,
        parallaxUv,
        parallaxDUdx,
        parallaxDUdy,
        ret);
    {
        const MaterialUvSample glintUv = GetGlintUvSample(uvCache, uvBindings);
        ApplyMaterialGlintInfo(materialInfo, glintUv.uv, glintUv.dUVdx, glintUv.dUVdy, ret);
    }
}

// Opens texture streaming's feedback scope: one footprint for the material, none per sample.
void SampleMaterialFromUvCacheRuntime(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    in float3 normalWSBase,
    in float3 posWS,
    in float3 vertexColorMultiplier,
    in MaterialInfo materialInfo,
    in uint materialFlags,
    in float3 dpdx,
    in float3 dpdy,
    out MaterialInputs ret)
{
    BeginMaterialStreamingFeedback(materialInfo.streamingFeedbackSlot, uvCache);
    SampleMaterialFromUvCacheRuntimeBody(uvCache, uvBindings, normalWSBase, posWS, vertexColorMultiplier, materialInfo, materialFlags, dpdx, dpdy, ret);
    MaterialsHostLeaveMaterialFeedback();
}

void SampleMaterialFromUvCacheRuntimeWithVertexTangent(
    in MaterialUvCache uvCache,
    in MaterialUvBindings uvBindings,
    in float3 normalWSBase,
    in float4 tangentWS,
    in float3 posWS,
    in float3 vertexColorMultiplier,
    in MaterialInfo materialInfo,
    in uint materialFlags,
    in float3 dpdx,
    in float3 dpdy,
    out MaterialInputs ret)
{
    // The scope covers the normal map resampled below as well.
    BeginMaterialStreamingFeedback(materialInfo.streamingFeedbackSlot, uvCache);
    SampleMaterialFromUvCacheRuntime(uvCache, uvBindings, normalWSBase, posWS, vertexColorMultiplier, materialInfo, materialFlags, dpdx, dpdy, ret);

    if (uvBindings.hasTbnSource && abs(tangentWS.w) > 0.5f && (materialFlags & MATERIAL_NORMAL_MAP) != 0u &&
        (materialFlags & MATERIAL_OBJECT_SPACE_NORMAL_MAP) == 0u)
    {
        const float3x3 normalTBN = BuildMaterialTBNFromVertexTangent(uvCache, uvBindings, normalWSBase, dpdx, dpdy, tangentWS);
        Texture2D<float4> normalTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(materialInfo.normalTextureIndex, materialInfo.normalStreamingTextureID))];
        SamplerState normalSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.normalSamplerIndex)];
        const MaterialUvSample normalUv = ResolveMaterialUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_NORMAL);
        float4 textureNormal = MaterialSampleTextureGrad(normalTexture, normalSamplerState, materialInfo.normalStreamingTextureID, normalUv.uv, normalUv.dUVdx, normalUv.dUVdy);
        float3 tangentSpaceNormal = DecodeMaterialNormalSample(textureNormal, materialInfo.normalChannels, materialFlags);
        ret.normalWS = normalize(mul(tangentSpaceNormal, normalTBN));
    }
    MaterialsHostLeaveMaterialFeedback();
}

// The material row evaluation reads: the compact evaluation row in material evaluation's compact variants, else the full row.
#if defined(VISUTIL_USE_COMPACT_MATERIAL_EVAL)
typedef MaterialEvalInfo MaterialEvaluationInfo;
#else
typedef MaterialInfo MaterialEvaluationInfo;
#endif

// Whether the material samples by object-space triplanar projection rather than UV sets. Object triplanar materials have their
// own evaluation variant (MaterialCompileObjectTriplanar -> PSO_OBJECT_TRIPLANAR), so each variant compiles one sampling path.
// Both in one shader made every material pay the triplanar path's registers: 18 samples a texture, 82 sample ops for four
// textures.
bool MaterialIsObjectTriplanar(uint materialFlags)
{
#if defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
#if defined(PSO_OBJECT_TRIPLANAR)
    return true;
#else
    return false;
#endif
#else
    return (materialFlags & MATERIAL_OBJECT_TRIPLANAR_STOCHASTIC) != 0u;
#endif
}

bool MaterialNeedsObjectSpaceNormalUv(uint materialFlags)
{
    return (materialFlags & MATERIAL_NORMAL_MAP) != 0u && MaterialUsesObjectSpaceNormalMap(materialFlags);
}

// Whether evaluation reads the geometry's UV sets (MaterialEvaluateAtGeometry's uvCache), so the host must fill them.
// needsDebugUv: the host's debug views show the first UV set.
bool MaterialNeedsUvData(MaterialEvaluationInfo materialInfo, uint materialFlags, bool needsDebugUv)
{
    const bool isObjectTriplanarMaterial = MaterialIsObjectTriplanar(materialFlags);
    const bool needsObjectSpaceNormalUv = MaterialNeedsObjectSpaceNormalUv(materialFlags);
#if MATERIAL_EVAL_COMPILED_UV_REQUIREMENTS
#if defined(PSO_BASE_COLOR_TEXTURE) || defined(PSO_OPACITY_TEXTURE) || defined(PSO_METALLIC_TEXTURE) || \
    defined(PSO_ROUGHNESS_TEXTURE) || defined(PSO_NORMAL_MAP) || defined(PSO_AO_TEXTURE) || \
    defined(PSO_EMISSIVE_TEXTURE) || defined(PSO_PARALLAX) || defined(PSO_OPENPBR_COAT_TEXTURES) || \
    defined(PSO_OPENPBR_FUZZ_TEXTURES)
    const bool hasCompiledMaterialUvConsumer = true;
#else
    const bool hasCompiledMaterialUvConsumer = false;
#endif
    return needsDebugUv ||
        needsObjectSpaceNormalUv ||
        (!isObjectTriplanarMaterial && (hasCompiledMaterialUvConsumer || materialInfo.glintEnabled != 0u));
#else
    return !isObjectTriplanarMaterial || needsObjectSpaceNormalUv || needsDebugUv;
#endif
}

// Evaluates a material's inputs on a geometry sample (materials.geometry.v1). uvCache and uvBindings hold the sample's UV sets
// when MaterialNeedsUvData asked for them.
void MaterialEvaluateAtGeometry(
    MaterialGeometrySample geometry,
    MaterialUvCache uvCache,
    MaterialUvBindings uvBindings,
    MaterialEvaluationInfo materialInfo,
    uint materialFlags,
    out MaterialInputs materialInputs)
{
    if (MaterialIsObjectTriplanar(materialFlags))
    {
        SampleObjectTriplanarStochasticMaterial(
            geometry.normalWS,
            geometry.normalOS,
            geometry.positionOS,
            geometry.vertexColor,
            geometry.dpdxOS,
            geometry.dpdyOS,
            geometry.normalMatrix,
            materialInfo,
            materialFlags,
            materialInputs);
    }
    else
    {
#if defined(VISUTIL_SPECIALIZED_MATERIAL_EVAL)
        SampleMaterialEvalFromUvCache(
            uvCache,
            uvBindings,
            geometry.normalWS,
            geometry.positionWS,
            geometry.vertexColor,
            materialInfo,
            materialFlags,
            geometry.dpdxWS,
            geometry.dpdyWS,
            materialInputs);
#else
        SampleMaterialFromUvCacheRuntimeWithVertexTangent(
            uvCache,
            uvBindings,
            geometry.normalWS,
            geometry.tangentWS,
            geometry.positionWS,
            geometry.vertexColor,
            materialInfo,
            materialFlags,
            geometry.dpdxWS,
            geometry.dpdyWS,
            materialInputs);
#endif
    }

    if (MaterialNeedsObjectSpaceNormalUv(materialFlags))
    {
#if defined(PSO_NORMAL_MAP)
        const MaterialUvSample objectNormalUv = GetBoundUvSample(uvCache, uvBindings, MATERIAL_TEXTURE_SLOT_NORMAL);
        Texture2D<float4> objectNormalTexture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveEvalTextureDescriptor(MATERIAL_RESOLVED_TEXTURE_NORMAL, materialInfo.normalTextureIndex, materialInfo.normalStreamingTextureID))];
        SamplerState objectNormalSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.normalSamplerIndex)];
        const float4 objectNormalSample = MaterialSampleTextureGrad(
            objectNormalTexture,
            objectNormalSamplerState,
            materialInfo.normalStreamingTextureID,
            objectNormalUv.uv,
            objectNormalUv.dUVdx,
            objectNormalUv.dUVdy,
            materialInputs);
        const float3 objectNormalOS = DecodeMaterialNormalSample(objectNormalSample, materialInfo.normalChannels, materialFlags);
        materialInputs.normalWS = normalize(mul(objectNormalOS, geometry.normalMatrix));
#endif
    }
}

#endif // MATERIALS_MATERIAL_INPUTS_HLSLI
