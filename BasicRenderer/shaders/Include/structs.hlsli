#ifndef __STRUCTS_HLSL__
#define __STRUCTS_HLSL__

struct PSInput {
    float4 position : SV_POSITION; // Screen-space position, required for rasterization
    float4 clipPosition : TEXCOORD0;
    float4 prevClipPosition : TEXCOORD1; // Previous frame position for motion vectors
    float4 positionWorldSpace : TEXCOORD2; // For world-space lighting
    float4 positionViewSpace : TEXCOORD3; // For cascaded shadows
    float3 normalWorldSpace : TEXCOORD4; // For world-space lighting
    float2 texcoord : TEXCOORD5;
    float3 color : TEXCOORD6; // For models with vertex colors
    float3 normalModelSpace : TEXCOORD7; // For debug view
    uint meshletIndex : TEXCOORD8; // For meshlet debug view
    float4 tangentWorldSpace : TEXCOORD9;
};

#include "CLodShaders/include/clodRasterTypes.hlsli"
// CLod's scene records: the mesh template table BasicRenderer reads is CLod's (CLod::MeshTemplates).
#include "CLodShaders/include/clodSceneTypes.hlsli"

#include "OitShaders/include/avboitTypes.hlsli"

struct ClippingPlane {
    float4 plane;
};

struct Camera {
    float4 positionWorldSpace;
    row_major matrix view;
    row_major matrix viewInverse;
    row_major matrix projection;
    row_major matrix projectionInverse;
    row_major matrix viewProjection;
    
    row_major matrix prevView;
    row_major matrix prevJitteredProjection;
    row_major matrix prevUnjitteredProjection;
    
    row_major matrix unjitteredProjection;

    ClippingPlane clippingPlanes[6];
    
    float fov;
    float aspectRatio;
    float zNear;
    float zFar;

    int depthBufferArrayIndex;
    uint depthResX;
    uint depthResY;
    uint numDepthMips;
    
    bool isOrtho;
    float2 UVScaleToNextPowerOf2;
    uint lodResY;
};

struct PerFrameBuffer {
    float4 ambientLighting;
    float4 shadowCascadeSplits;
    
    uint mainCameraIndex;
    uint numLights;
    uint numDirectionalClipmaps;
    
    unsigned int activeEnvironmentIndex;
    
    uint outputType;
    uint screenResX;
    uint screenResY;
    uint lightClusterGridSizeX;
    
    uint lightClusterGridSizeY;
    uint lightClusterGridSizeZ;
    uint lightGridTileSize; // light grid tile, pixels square (lightGrid.hlsli)
    float clusterZSplitDepth; // view-space depth to switch to log
    
    uint frameIndex; // total frames rendered
    float deltaTime; // the frame's elapsed seconds (PerFrameCB)
    uint terrainStochasticSamplingEnabled;
    uint terrainStochasticDiffuseEnabled;
    uint terrainStochasticNormalEnabled;
    uint terrainStochasticDerivativeNormalsEnabled;
    float terrainStochasticBlendCurve;
    uint terrainGaussianStochasticEnabled;
    float clodNormalSpreadRoughnessCap; // stage 6 step 3 (clodNormalSpread.hlsli); was terrainStochasticRegisterPad
    float clodNormalSpreadRoughnessScale; // stage 6 step 3 (clodNormalSpread.hlsli); was terrainStochasticPad0
    float clodDebugMaterialRoughnessPlusOne; // stage 6 step 3 diagnostics (clodNormalSpread.hlsli), 0 off; was terrainStochasticPad1
    float clodDebugMaterialMetallicPlusOne;  // was terrainStochasticPad2
    uint parallaxOcclusionMappingEnabled;
    uint terrainParallaxOcclusionMappingEnabled;
    float terrainParallaxHeightScale;
    uint terrainParallaxMaxSteps;
    float heightFadeStartDistance;
    float heightFadeEndDistance;
    uint terrainRvtEnabled;
    uint terrainRvtForceDirectFallback;
    uint terrainRvtDebugView;
    uint terrainRvtTelemetryEnabled;
    float terrainReyesDisplacementScale;
    float objectReyesDisplacementScale;
    float objectParallaxHeightScale;
    uint sunLightIndex; // Light buffer index of the sun, LIGHT_INDEX_NONE without one (PerFrameCB).
    uint sunLightSlot; // Its position in the active-index list.
    uint vsmDebugLightIndex; // Light buffer index whose virtual shadow map the VSM debug views show (vsmDebugLight).
    uint numDirectionalLights; // Directional lights in the light buffer (PerFrameCB).
    uint textureImageTableDescriptorIndex; // The frame's texture image table (materialTextureBinding.hlsli); was padding.
    float materialTimeSeconds; // Material programs' `time`: seconds since start, wrapped at 16384 s (PerFrameCB); was padding.
    uint subsurfaceRayTraced; // OP10.7: the ray traced subsurface pass runs (PerFrameCB; formSurface.hlsli FormSurfaceFoldSubsurface); was padding.
    float previousMaterialTimeSeconds; // materialTimeSeconds of the frame before (PerFrameCB)
    uint materialValuesChanged; // 1: this frame is the first to bind its material program storage (PerFrameCB)
    uint2 perFramePadding;
};

struct BoundingSphere {
    float4 sphere;
};

// One analytic light. Mirrors LightInfo in ShaderBuffers.h; lightModel.hlsli evaluates it.
struct LightInfo {
    uint type; // LIGHT_TYPE_* (lightModel.hlsli)
    float innerConeCos; // Spot: full intensity inside this cone (cosine of the half-angle).
    float outerConeCos; // Spot: zero outside this cone.
    int shadowViewInfoIndex; // Directional: first clipmap's slot in DirectionalLightCascadeBuffer; -1 if none.

    float4 posWorldSpace;
    float4 dirWorldSpace; // Direction light travels: the spot axis, or toward the ground for the sun.
    float4 color; // rgb color, w intensity.

    BoundingSphere boundingSphere; // Point/spot culling bounds (the spot's is its cone's).

    float range; // Point/spot: the distance falloff reaches zero at.
    float sourceRadius; // Point/spot: emitter radius. Bounds the falloff near the light; area for soft shadows.
    float sourceHalfAngleDegrees; // Directional: angular radius of the disc. 0: unset.
    uint shadowCaster;

    uint generation; // Bumped whenever this slot is given to a light, so a slot index from a past frame can be checked.
    uint pad0;
    uint pad1;
    uint pad2;
};

// The material table row (PerMaterialCB in ShaderBuffers.h; Materials_Cutover.md stage 14e): what hosts read beside a material's
// program. The material flags, the opacity micromap identity, and the surface identity and record flags the program host
// stores. Nothing a material evaluates with (OP7.3).
struct MaterialInfo {
    uint materialFlags;
    uint ommIdentity; // opacity micromaps baked for this material (CLodOpacityMicromapCache.h), else 0
    uint surfaceFlags;
    uint recordFlags; // surfaceFlags with the metallic (8), coat (9), fuzz (10) and glint (12) bits a program's pixel stores

    uint2 sourceMaterialId;
    uint semanticFamily;
    uint diagnosticReason;
};

// A material's coverage row (PerMaterialCoverageCB in ShaderBuffers.h; docs/material/Materials_Cutover.md stage 10).
#define MATERIAL_COVERAGE_READ_COUNT_MASK 0x3u
#define MATERIAL_COVERAGE_CHANNEL_SHIFT 8u
#define MATERIAL_COVERAGE_UV_SET_SHIFT 16u // reads: the UV set the coverage samples (OP6.1)
#define MATERIAL_COVERAGE_UV_SET_MASK 0xFu
struct MaterialCoverageInfo {
    uint rasterFlags;
    uint reads;
    float factor;
    float cutoff;
    float4 uvTransformLinearDelta;
    float2 uvTransformOffset;
    uint ommIdentity;
    uint source;
    uint4 read0; // texture descriptor, sampler descriptor, streaming texture id, 0
    uint4 read1;
    float4 rayTransmission; // rgb: what a ray keeps crossing one face of the covered surface (0: opaque); w: 1 thick (rayAbsorption between faces), 2 a thin sheet's unscattered light (rayAbsorption by the ray's angle)
    float4 rayAbsorption;   // rgb: a thick surface's volume absorption sigma_a (1/m); a thin sheet's optical thickness, w its loss toward grazing angles
};

struct TextureStreamingGPUInfo {
    uint flags;
    uint totalMipCount;
    uint residentTopMip;
    uint residentMipCount;

    uint fullWidth;
    uint fullHeight;

    uint requestedTopMip;
    uint pendingTopMip;
    uint bindingRevisionLo;
    uint bindingRevisionHi;
	uint imageDescriptorIndex;
	uint samplerDescriptorIndex;
};

struct SingleMatrix {
    row_major matrix value;
};

struct PerObjectBuffer {
    row_major matrix model;
    row_major matrix prevModel;
    row_major matrix modelInverse;
    uint normalMatrixBufferIndex;
    uint objectFlags;
    uint stableSceneIdLo;
    uint stableSceneIdHi;
};

// A mesh's material record (PerMeshCB).
struct PerMeshBuffer {
    uint materialDataIndex;
    uint rasterBucketIndex;
    uint routes; // CLOD_ROUTE_*
};

// A mesh instance's template row: CLod's table (clodSceneTypes.hlsli). materialSlotBase is the first material record
// (PerMeshBuffer row): the mesh's own, an override's or a palette's.
typedef ClodMeshTemplate PerMeshInstanceBuffer;

struct PerInstanceTransformBuffer {
    row_major matrix model;
    row_major matrix prevModel;
    row_major matrix modelInverse;
    uint normalMatrixBufferIndex;
    uint objectFlags;
    uint stableSceneIdLo;
    uint stableSceneIdHi;
};

struct InstanceDrawRecordBuffer {
    uint meshTemplateIndex;
    uint instanceTransformIndex;
    uint skinnedAssemblyPlacementIndex;
    uint skinningTypeSlot;
    uint expectedMeshIdentityLo;
    uint expectedMeshIdentityHi;
};

struct SkinnedAssemblyPlacementBuffer {
    uint instanceTransformIndex;
    uint skinningTypeSlot;
    uint stableSceneId;
    uint generation;
    float4 localBoundingSphere;
    float boundsScale;
    uint phaseSeed;
    uint slotTransformIndex;
    uint slotCount;
};

// One active light as the light grid culls it (lightCulling.hlsl, Builtin::Light::CullingRecords).
struct LightCullingRecord {
    float4 sphere; // View-space centre and radius; a negative radius is a directional light, which reaches everything.
    uint lightIndex; // Light buffer index.
    uint3 pad;
};

struct GTAOConstants {
    uint2 ViewportSize;
    float2 ViewportPixelSize; // .zw == 1.0 / ViewportSize.xy

    float2 DepthUnpackConsts;
    float2 CameraTanHalfFOV;

    float2 NDCToViewMul;
    float2 NDCToViewAdd;

    float2 NDCToViewMul_x_PixelSize;
    float EffectRadius; // world (viewspace) maximum size of the shadow
    float EffectFalloffRange;

    float RadiusMultiplier;
    float2 SourceDepthUVScale;
    float Padding0;
    float FinalValuePower;
    float DenoiseBlurBeta;

    float SampleDistributionPower;
    float ThinOccluderCompensation;
    float DepthMIPSamplingOffset;
    int NoiseIndex; // frameIndex % 64 if using TAA or 0 otherwise
};

struct GTAOInfo {
    GTAOConstants g_GTAOConstants;
};

struct FragmentInfo {
    float2 pixelCoords;
    float3 fragPosWorldSpace;
    float3 fragPosViewSpace;
    float3 normalWS;
    // Closure 0, the slab's base layer (MakeSlabMaterialBase; deferred: as material evaluation stored it).
    float3 diffuseColor;
    float3 F0;
    float baseDiffuseRoughness; // EON sigma
    float coatF0; // A coat's F0, from a surface's base (FillFragmentInfoFromBase); deferred reads its stored cover.
    float coatDarkening; // OpenPBR coat_darkening from the material's row (the dielectric cover's darkening; 1 physical).
    float alpha;
    float diffuseAmbientOcclusion;
    float3 bentNormalWS; // The least occluded direction, from screen-space AO when it has one; normalWS otherwise.
    float perceptualRoughnessUnclamped;
    float perceptualRoughness;
    float roughness; // GGX alpha: perceptualRoughness squared.
    float3 emissive;
    float3 viewWS;
    float NdotV;
    float3 reflectedWS;
    uint materialFlags;
    uint selectedMaterialMipLevel;
    uint selectedMaterialMipMaxLevel;
    uint parallaxApplied;
    float geometricHeightDebug;
};

struct EnvironmentInfo {
    uint cubeMapDescriptorIndex;
    uint prefilteredCubemapDescriptorIndex;
    uint pad[2];
};

// Order-2 SH irradiance, convolved and with the basis constants applied (EnvironmentSH in ShaderBuffers.h).
// brightIrradiance: rgb, the irradiance of the part above ENVIRONMENT_BRIGHT_LUMINANCE on a surface that faces the cone's axis. It is
// not in the coefficients (environmentIrradiance.hlsli); zero when it is, or when there is none.
// brightCone: the cone that holds every texel above ENVIRONMENT_BRIGHT_LUMINANCE, xyz its axis and w 1 - cos(half-angle), w = 0
// when there is none (ShaderBuffers.h). brightCdf: the cumulative distribution over the cone's polar grid
// (environmentBright.hlsli).
#define ENVIRONMENT_BRIGHT_LUMINANCE 10.0f
#ifndef ENVIRONMENT_BRIGHT_GRID // Tests build a smaller table: a root buffer's element stays below 2048 bytes.
#define ENVIRONMENT_BRIGHT_GRID 32u
#endif
struct EnvironmentSH {
    float4 coefficients[9];
    float4 brightCone;
    float4 brightIrradiance;
    float brightCdf[ENVIRONMENT_BRIGHT_GRID * ENVIRONMENT_BRIGHT_GRID];
};

struct LPMConstants
{
    uint u_ctl[24 * 4];
    uint shoulder;
    uint con;
    uint soft;
    uint con2;
    uint clip;
    uint scaleOnly;
    uint displayMode;
    uint pad;
    float4x4 inputToOutputMatrix;
};

static const uint MATERIAL_DEBUG_INVALID_MIP_LEVEL = 0xffffffffu;

struct SARPSurfaceRecordV1
{
    uint2 sourceObjectId;
    uint2 sourceMaterialId;
    uint materialTableIndex;
    uint semanticFamilyAndPayload;
    uint flags;
    uint diagnosticReason;
};

struct SkinningInstanceGPUInfo
{
    // Offset into Builtin::SkeletonResources::BoneTransforms, which stores
    // row-vector inverseBind * animatedGlobal skin matrices.
    uint transformOffsetMatrices;
    // Kept for CPU/debug compatibility; forward skinning no longer reads this in shaders.
    uint invBindOffsetMatrices;
    uint inverseSkinOffsetMatrices;
    uint boneCount;
    uint flags;
    uint pad0;
    uint previousTransformOffsetMatrices;
    uint stableSceneId;
	uint boneRemapDescriptor;
	uint boneRemapOffset;
	uint sourceBoneCount;
	uint skeletonLodVariant;
};

// Legacy/cache compatibility bit. Palette orientation is now canonical and does
// not vary per instance.
static const uint SkinningInstanceFlag_RowVectorSkinMatrix = 1u << 0;
static const uint SkinningInstanceFlag_ProceduralWindType = 1u << 1;

#include "clodHostSceneTypes.hlsli"
#include "CLodShaders/include/clodClusterTypes.hlsli"

#endif // __STRUCTS_HLSL__
