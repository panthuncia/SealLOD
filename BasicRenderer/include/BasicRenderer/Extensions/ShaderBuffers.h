#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <ORGModuleServices/Modules/ModuleRootAbi.h>
#include <DirectXMath.h>
#include "ThirdParty/meshoptimizer/clusterlod.h"
#include "BasicRenderer/Assets/ClusterLODShaderTypes.h"
#include <CLod/Runtime/CLodGpuTypes.h>
#include <CLod/Runtime/CLodSceneLayouts.h>
#include <Materials/MaterialGpuTypes.h>

struct ClippingPlane {
	DirectX::XMFLOAT4 plane;
};

struct CameraInfo {
    DirectX::XMFLOAT4 positionWorldSpace;
    DirectX::XMMATRIX view;
    DirectX::XMMATRIX viewInverse;
    DirectX::XMMATRIX jitteredProjection;
    DirectX::XMMATRIX projectionInverse;
	DirectX::XMMATRIX viewProjection;

    DirectX::XMMATRIX prevView;
	DirectX::XMMATRIX prevJitteredProjection;
    DirectX::XMMATRIX prevUnjitteredProjection;

    DirectX::XMMATRIX unjitteredProjection;

	ClippingPlane clippingPlanes[6];

	float fov;
	float aspectRatio;
	float zNear;
	float zFar;

    int depthBufferArrayIndex = -1;
    unsigned int depthResX;
	unsigned int depthResY;
    uint32_t numDepthMips;

    unsigned int isOrtho = 0; // bool
	DirectX::XMFLOAT2 uvScaleToNextPowerOfTwo = { 1.0f, 1.0f }; // Scale to next power of two, for linear depth buffer
    unsigned int lodResY = 0; // Final-presentation height used for screen-space LOD error.
};
static_assert(sizeof(CameraInfo) == sizeof(clod::CLodCamera), "CLod reads CameraInfo rows as its cameras.");

struct PerFrameCB {
    DirectX::XMVECTOR ambientLighting;
    DirectX::XMVECTOR shadowCascadeSplits;

	unsigned int mainCameraIndex;
	//unsigned int activeLightIndicesBufferIndex;
    //unsigned int lightBufferIndex;
    unsigned int numLights;

    //unsigned int pointLightCubemapBufferIndex;
    //unsigned int spotLightMatrixBufferIndex;
    //unsigned int directionalLightCascadeBufferIndex;
    unsigned int numDirectionalClipmaps;

    unsigned int activeEnvironmentIndex;
    //unsigned int environmentBufferDescriptorIndex;
	
    //unsigned int environmentBRDFLUTIndex;
	//unsigned int environmentBRDFLUTSamplerIndex;

    unsigned int outputType;
    unsigned int screenResX;
    unsigned int screenResY;
    unsigned int lightClusterGridSizeX;

    unsigned int lightClusterGridSizeY;
	unsigned int lightClusterGridSizeZ;
    unsigned int lightGridTileSize; // light grid tile, pixels square (lightGrid.hlsli)
    float clusterZSplitDepth; // view-space depth to switch to log

    unsigned int frameIndex; // total frames rendered (the materials' `frame` input)
    // The frame's elapsed seconds (M6 step 4: kept recordings bake no per-frame root constants; was a padding word). The VSM's
    // receiver settings that followed frameIndex moved to Vsm::Frame.
    float deltaTime = 0.0f;
    unsigned int terrainStochasticSamplingEnabled = 1u;
    unsigned int terrainStochasticDiffuseEnabled = 1u;
    unsigned int terrainStochasticNormalEnabled = 1u;
    unsigned int terrainStochasticDerivativeNormalsEnabled = 1u;
    float terrainStochasticBlendCurve = 0.65f;
    unsigned int terrainGaussianStochasticEnabled = 0u;
    // Stage 6 step 3: clodNormalSpreadRoughnessCap (CLodCommon.h), read by CLod material evaluation (clodNormalSpread.hlsli).
    float clodNormalSpreadRoughnessCap = 0.0f;
    // Keep these scalar on both CPU and HLSL. An HLSL uint3 cannot straddle a
    // 16-byte constant-buffer register, while XMUINT3 has only scalar alignment.
    // Stage 6 step 3: clodNormalSpreadRoughnessScale (CLodCommon.h), read by CLod material evaluation (clodNormalSpread.hlsli).
    float clodNormalSpreadRoughnessScale = 0.0f;
    // Stage 6 step 3 diagnostics: clodDebugMaterialRoughness / clodDebugMaterialMetallic (CLodCommon.h) plus one; 0 off, so binaries
    // that still write these words as padding (0) leave materials alone.
    float clodDebugMaterialRoughnessPlusOne = 0.0f;
    float clodDebugMaterialMetallicPlusOne = 0.0f;
    unsigned int parallaxOcclusionMappingEnabled = 1u;
    unsigned int terrainParallaxOcclusionMappingEnabled = 1u;
    float terrainParallaxHeightScale = 0.03f;
    unsigned int terrainParallaxMaxSteps = 16u;
    float heightFadeStartDistance = 2048.0f;
    float heightFadeEndDistance = 8192.0f;
    unsigned int terrainRvtEnabled = 0u;
    unsigned int terrainRvtForceDirectFallback = 0u;
    unsigned int terrainRvtDebugView = 0u;
    unsigned int terrainRvtTelemetryEnabled = 0u;
    float terrainReyesDisplacementScale = 8.0f;
    float objectReyesDisplacementScale = 1.0f;
    float objectParallaxHeightScale = 1.0f;
    // The sun: the first shadow-casting directional light, else the first directional one (LightManager::GetSunLight).
    // sunLightIndex indexes the light buffer and sunLightSlot the active-index list; both are 0xFFFFFFFF without one.
    unsigned int sunLightIndex = 0xFFFFFFFFu;
    unsigned int sunLightSlot = 0xFFFFFFFFu;
    // The light whose virtual shadow map the VSM debug views show: the vsmDebugLight setting, else the sun.
    unsigned int vsmDebugLightIndex = 0xFFFFFFFFu;
    unsigned int numDirectionalLights = 0u; // Directional lights in the light buffer.
    // The descriptor index of the frame's texture image table (TextureStreamingManager::PublishedImageTableDescriptorIndex).
    // Shaders read the table through it, not through a declared binding, so its publications re-record nothing (M6 step 5;
    // was trailing padding).
    unsigned int textureImageTableDescriptorIndex = 0xFFFFFFFFu;
    // Material programs' `time` (Materials_Language_Reference.md §1.5; Materials_Cutover.md stage 3d): seconds since the renderer
    // started, the sum of the frames' deltaTime, wrapped at 16384 s (a float keeps about 1 ms there). Was trailing padding.
    float materialTimeSeconds = 0.0f;
};

static_assert(offsetof(PerFrameCB, clodNormalSpreadRoughnessCap) == 112, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, clodNormalSpreadRoughnessScale) == 116, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, clodDebugMaterialRoughnessPlusOne) == 120, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, clodDebugMaterialMetallicPlusOne) == 124, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, parallaxOcclusionMappingEnabled) == 128, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, terrainParallaxOcclusionMappingEnabled) == 132, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, terrainParallaxHeightScale) == 136, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, terrainParallaxMaxSteps) == 140, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, heightFadeStartDistance) == 144, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, heightFadeEndDistance) == 148, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, terrainRvtEnabled) == 152, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, terrainRvtForceDirectFallback) == 156, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, terrainRvtDebugView) == 160, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, terrainRvtTelemetryEnabled) == 164, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, terrainReyesDisplacementScale) == 168, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, objectReyesDisplacementScale) == 172, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, objectParallaxHeightScale) == 176, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, sunLightIndex) == 180, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, textureImageTableDescriptorIndex) == 196, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, materialTimeSeconds) == 200, "PerFrameCB layout mismatch.");
static_assert(sizeof(PerFrameCB) == 208, "PerFrameCB layout mismatch.");

// Object flags (shared with HLSL OBJECT_FLAG_* defines)
static constexpr unsigned int OBJECT_FLAG_REVERSE_WINDING = 1u << 0;

struct PerObjectCB {
    DirectX::XMMATRIX modelMatrix;
    DirectX::XMMATRIX prevModelMatrix;
    DirectX::XMMATRIX modelInverseMatrix;
    unsigned int normalMatrixBufferIndex;
    unsigned int objectFlags;
    unsigned int stableSceneIdLo;
    unsigned int stableSceneIdHi;
};
// The renderer's clod.scene implementation (shaders/include/clodHostScene.hlsli) copies these rows into CLod's
// ClodInstanceTransform.

// A mesh's material record (Builtin::PerMeshBuffer row): its material's table row, evaluation bins and raster bucket.
// Mesh geometry lives in the mesh's CLod metadata (MeshGeometryInfo on the CPU).
struct PerMeshCB {
    unsigned int materialDataIndex;
    unsigned int materialEvalCompileFlagsID;
    unsigned int materialReyesEvalCompileFlagsID;
    unsigned int rasterBucketIndex;
};

// CLod's mesh template row (CLod/Runtime/CLodSceneLayouts.h).
using PerMeshInstanceCB = clod::CLodMeshTemplate;

using PerInstanceTransformCB = PerObjectCB;

// A draw (Builtin::InstanceDrawRecordBuffer row, HLSL InstanceDrawRecordBuffer). The renderer's clod.scene implementation
// hands CLod the first two fields as its ClodDrawRecord.
struct InstanceDrawRecordCB {
    uint32_t meshTemplateIndex;
    uint32_t instanceTransformIndex;
    uint32_t skinnedAssemblyPlacementIndex = 0xFFFFFFFFu;
    // Authoritative expanded skeleton type for assembled draws. Keeping this on the draw record lets ordinary skinning
    // resolve transient wind slots without introducing a placement-buffer dependency in every raster pass.
    uint32_t skinningTypeSlot = 0xFFFFFFFFu;
    // Authored with the placement/group transaction, independently of the mesh template and CLod metadata tables selected
    // later by the GPU. CLod's mesh identity validation (CLOD_MESH_IDENTITY_VALIDATION) reads it (ClodHostDrawMeshIdentity).
    uint32_t expectedMeshIdentityLo = 0u;
    uint32_t expectedMeshIdentityHi = 0u;
};
static_assert(sizeof(InstanceDrawRecordCB) == 24u, "InstanceDrawRecordCB must match HLSL InstanceDrawRecordBuffer.");

struct PerMaterialCB {
    unsigned int materialFlags;
    unsigned int baseColorTextureIndex;
    unsigned int baseColorSamplerIndex;
    unsigned int normalTextureIndex;

    unsigned int normalSamplerIndex;
    unsigned int metallicTextureIndex;
    unsigned int metallicSamplerIndex;
	unsigned int roughnessTextureIndex;

	unsigned int roughnessSamplerIndex;
    unsigned int emissiveTextureIndex;
    unsigned int emissiveSamplerIndex;
    unsigned int aoMapIndex;

    unsigned int aoSamplerIndex;
    unsigned int heightMapIndex;
    unsigned int heightSamplerIndex;
	unsigned int opacityTextureIndex;
	
    unsigned int opacitySamplerIndex;
    float metallicFactor;
    float roughnessFactor;
    float ambientStrength;
    
    float specularStrength;
    float textureScale;
    float heightMapScale;
    float alphaCutoff;
	float geometricDisplacementMin;
	float geometricDisplacementMax;
    unsigned int geometricDisplacementEnabled;
    unsigned int terrainSetIndex;

    DirectX::XMFLOAT4 baseColorFactor;
    DirectX::XMFLOAT4 emissiveFactor;
    DirectX::XMUINT4 baseColorChannels;

    DirectX::XMUINT3 normalChannels;
    unsigned int compileFlagsID;

	unsigned int aoChannel;
    unsigned int heightChannel;
    unsigned int metallicChannel;
    unsigned int roughnessChannel;
    
    DirectX::XMUINT3 emissiveChannels;
	unsigned int rasterBuckedIndex;

	unsigned int baseColorUvSetIndex;
	unsigned int normalUvSetIndex;
	unsigned int metallicUvSetIndex;
	unsigned int roughnessUvSetIndex;

	unsigned int emissiveUvSetIndex;
	unsigned int aoUvSetIndex;
	unsigned int heightUvSetIndex;
	unsigned int opacityUvSetIndex;

	unsigned int openPBRMaterialDataIndex;
    unsigned int baseColorStreamingTextureID;
    unsigned int normalStreamingTextureID;
    unsigned int metallicStreamingTextureID;
    unsigned int roughnessStreamingTextureID;
    unsigned int emissiveStreamingTextureID;
    unsigned int aoStreamingTextureID;
    unsigned int heightStreamingTextureID;
    unsigned int opacityStreamingTextureID;
    DirectX::XMFLOAT2 reyesUvDensity = { 1.0f, 1.0f };
    float objectSurfaceTexelDensity = 1.0f;
    unsigned int objectSurfaceSamplingMode = 0u;
    DirectX::XMUINT2 sourceMaterialId = {};
    unsigned int semanticFamily = 0u;
    unsigned int surfaceFlags = 0u;
    DirectX::XMFLOAT4 glintParameters = { 1.0e6f, 0.02f, 1.0f, 0.0f }; // PackMaterialGlint (MaterialDescription.h)
    unsigned int glintEnabled = 0u;
    unsigned int diagnosticReason = 0u;
    // CLodOpacityMicromapCache.h's OpacityMicromapIdentity of an alpha-tested material, else 0: the path tracer's
    // cluster BVH uses micromaps baked for this identity only.
    unsigned int ommIdentity = 0u;
    unsigned int padOmm = 0u;
    // KHR_texture_transform, encoded so zero is the identity (BuildMaterialUvTransformGpu in MaterialDescription.h).
    DirectX::XMFLOAT4 uvTransformLinearDelta = { 0.0f, 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT2 uvTransformOffset = { 0.0f, 0.0f };
    // Texture streaming's feedback slot: the material row's own slot + 1 (0: none). Shaders write one footprint per
    // material evaluation to it (TextureStreamingManager, materialStreamingFeedback in utilities.hlsli).
    unsigned int streamingFeedbackSlot = 0u;
    unsigned int padStreamingFeedback = 0u;
};

static_assert(sizeof(PerMaterialCB) == 372, "PerMaterialCB must match HLSL MaterialInfo stride.");
static_assert(offsetof(PerMaterialCB, ommIdentity) == 332, "PerMaterialCB layout mismatch.");
static_assert(offsetof(PerMaterialCB, uvTransformLinearDelta) == 340, "PerMaterialCB layout mismatch.");
static_assert(offsetof(PerMaterialCB, uvTransformOffset) == 356, "PerMaterialCB layout mismatch.");

// A material's coverage (docs/material/Materials_Cutover.md stage 10): the row every alpha test reads (raster, software raster,
// ray any-hit) and the raster flags CLod decides by. Coverage is factor x read 0's channel x read 1's channel at the transformed
// UV, against cutoff. A row bound to a program carries the program's coverage (slab::mg::DeriveCoverageRow); any other row
// carries the description's (base colour alpha, opacity alpha). HLSL MaterialCoverageInfo (structs.hlsli).
inline constexpr const char* kPerMaterialCoverageBuffer = "Builtin::PerMaterialCoverageBuffer";
inline constexpr unsigned int kMaterialCoverageReadCountMask = 0x3u;  // reads: read count (0-2)
inline constexpr unsigned int kMaterialCoverageChannelShift = 8u;     // reads: read i's channel at bits 8 + 2i
inline constexpr unsigned int kMaterialCoverageSourceDescription = 0u;
inline constexpr unsigned int kMaterialCoverageSourceProgram = 1u;           // class 0 or 1: the program's coverage
inline constexpr unsigned int kMaterialCoverageSourceProgramProjection = 2u; // class 2 or 3: the class 1 projection
struct PerMaterialCoverageCB {
    unsigned int rasterFlags = 0u; // CLOD_RASTER_FLAG_*: alpha test 1, double-sided 2, terrain 4
    unsigned int reads = 0u;
    float factor = 1.0f;
    float cutoff = 0.5f;
    DirectX::XMFLOAT4 uvTransformLinearDelta = { 0.0f, 0.0f, 0.0f, 0.0f }; // as PerMaterialCB's: zero is the identity
    DirectX::XMFLOAT2 uvTransformOffset = { 0.0f, 0.0f };
    // The opacity micromaps' identity (PerMaterialCB::ommIdentity), 0 when the row's coverage is not the one they were baked from.
    unsigned int ommIdentity = 0u;
    unsigned int source = 0u; // kMaterialCoverageSource*: diagnostics only
    DirectX::XMUINT4 read0 = { 0u, 0u, 0u, 0u }; // texture descriptor, sampler descriptor, streaming texture id, 0
    DirectX::XMUINT4 read1 = { 0u, 0u, 0u, 0u };
};
static_assert(sizeof(PerMaterialCoverageCB) == 80, "PerMaterialCoverageCB must match HLSL MaterialCoverageInfo stride.");

struct PerMaterialEvalCB {
    unsigned int materialFlags;
    unsigned int baseColorTextureIndex;
    unsigned int baseColorSamplerIndex;
    unsigned int normalTextureIndex;

    unsigned int normalSamplerIndex;
    unsigned int metallicTextureIndex;
    unsigned int metallicSamplerIndex;
    unsigned int roughnessTextureIndex;

    unsigned int roughnessSamplerIndex;
    unsigned int emissiveTextureIndex;
    unsigned int emissiveSamplerIndex;
    unsigned int aoMapIndex;

    unsigned int aoSamplerIndex;
    unsigned int heightMapIndex;
    unsigned int heightSamplerIndex;
    unsigned int opacityTextureIndex;

    unsigned int opacitySamplerIndex;
    float metallicFactor;
    float roughnessFactor;
    float heightMapScale;

    float alphaCutoff;
    float geometricDisplacementMin;
    float geometricDisplacementMax;
    unsigned int geometricDisplacementEnabled;

    DirectX::XMFLOAT4 baseColorFactor;
    DirectX::XMFLOAT4 emissiveFactor;
    DirectX::XMUINT4 baseColorChannels;

    DirectX::XMUINT3 normalChannels;
    unsigned int terrainSetIndex;

    unsigned int aoChannel;
    unsigned int heightChannel;
    unsigned int metallicChannel;
    unsigned int roughnessChannel;

    DirectX::XMUINT3 emissiveChannels;
    unsigned int openPBRMaterialDataIndex;

    unsigned int baseColorUvSetIndex;
    unsigned int normalUvSetIndex;
    unsigned int metallicUvSetIndex;
    unsigned int roughnessUvSetIndex;

    unsigned int emissiveUvSetIndex;
    unsigned int aoUvSetIndex;
    unsigned int heightUvSetIndex;
    unsigned int opacityUvSetIndex;
    unsigned int baseColorStreamingTextureID;
    unsigned int normalStreamingTextureID;
    unsigned int metallicStreamingTextureID;
    unsigned int roughnessStreamingTextureID;
    unsigned int emissiveStreamingTextureID;
    unsigned int aoStreamingTextureID;
    unsigned int heightStreamingTextureID;
    unsigned int opacityStreamingTextureID;
    DirectX::XMFLOAT2 reyesUvDensity = { 1.0f, 1.0f };
    float objectSurfaceTexelDensity = 1.0f;
    unsigned int objectSurfaceSamplingMode = 0u;
    DirectX::XMUINT2 sourceMaterialId = {};
    unsigned int semanticFamily = 0u;
    unsigned int surfaceFlags = 0u;
    DirectX::XMFLOAT4 glintParameters = { 1.0e6f, 0.02f, 1.0f, 0.0f }; // PackMaterialGlint (MaterialDescription.h)
    unsigned int glintEnabled = 0u;
    unsigned int diagnosticReason = 0u;
    DirectX::XMUINT2 padGlint = {};
    // KHR_texture_transform, encoded so zero is the identity (BuildMaterialUvTransformGpu in MaterialDescription.h).
    DirectX::XMFLOAT4 uvTransformLinearDelta = { 0.0f, 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT2 uvTransformOffset = { 0.0f, 0.0f };
    // Texture streaming's feedback slot: the material row's own slot + 1 (0: none). Shaders write one footprint per
    // material evaluation to it (TextureStreamingManager, materialStreamingFeedback in utilities.hlsli).
    unsigned int streamingFeedbackSlot = 0u;
    unsigned int padStreamingFeedback = 0u;
};

static_assert(sizeof(PerMaterialEvalCB) == 352, "PerMaterialEvalCB must match HLSL MaterialEvalInfo stride.");
static_assert(offsetof(PerMaterialEvalCB, geometricDisplacementEnabled) == 92, "PerMaterialEvalCB layout mismatch.");
static_assert(offsetof(PerMaterialEvalCB, baseColorFactor) == 96, "PerMaterialEvalCB layout mismatch.");
static_assert(offsetof(PerMaterialEvalCB, emissiveStreamingTextureID) == 240, "PerMaterialEvalCB layout mismatch.");
static_assert(offsetof(PerMaterialEvalCB, reyesUvDensity) == 256, "PerMaterialEvalCB layout mismatch.");
static_assert(offsetof(PerMaterialEvalCB, glintParameters) == 288, "PerMaterialEvalCB layout mismatch.");
static_assert(offsetof(PerMaterialEvalCB, glintEnabled) == 304, "PerMaterialEvalCB layout mismatch.");
static_assert(offsetof(PerMaterialEvalCB, uvTransformLinearDelta) == 320, "PerMaterialEvalCB layout mismatch.");
static_assert(offsetof(PerMaterialEvalCB, uvTransformOffset) == 336, "PerMaterialEvalCB layout mismatch.");

struct PerMaterialOpenPBRCB {
    float baseWeight;
    DirectX::XMFLOAT3 baseColor;
    float baseDiffuseRoughness;
    float baseMetalness;
    float subsurfaceWeight;
    float subsurfaceRadius;

    DirectX::XMFLOAT3 subsurfaceColor;
    float subsurfaceScatterAnisotropy;
    DirectX::XMFLOAT3 subsurfaceRadiusScale;
    float specularWeight;

    DirectX::XMFLOAT3 specularColor;
    float specularRoughness;
    float specularRoughnessAnisotropy;
    float specularIor;
    DirectX::XMFLOAT2 specularAnisotropyRotationCosSin;

    float coatWeight;
    DirectX::XMFLOAT3 coatColor;
    float coatRoughness;
    float coatRoughnessAnisotropy;
    float coatIor;
    float coatDarkening;
    DirectX::XMFLOAT2 coatAnisotropyRotationCosSin;

    float fuzzWeight;
    DirectX::XMFLOAT3 fuzzColor;
    float fuzzRoughness;
    float transmissionWeight;
    DirectX::XMFLOAT3 transmissionColor;
    float transmissionDepth;

    DirectX::XMFLOAT3 transmissionScatter;
    float transmissionScatterAnisotropy;
    float transmissionDispersionScale;
    float transmissionDispersionAbbeNumber;
    float thinFilmWeight;
    float thinFilmThickness;
    float thinFilmIor;
    float emissionLuminance;

    DirectX::XMFLOAT3 emissionColor;
    float geometryOpacity;
    unsigned int geometryThinWalled;
    unsigned int pad0;
    unsigned int pad1;
    unsigned int pad2;

    unsigned int coatColorTextureIndex;
    unsigned int coatColorSamplerIndex;
    unsigned int coatWeightTextureIndex;
    unsigned int coatWeightSamplerIndex;

    unsigned int coatRoughnessTextureIndex;
    unsigned int coatRoughnessSamplerIndex;
    unsigned int fuzzColorTextureIndex;
    unsigned int fuzzColorSamplerIndex;

    unsigned int fuzzWeightTextureIndex;
    unsigned int fuzzWeightSamplerIndex;
    unsigned int fuzzRoughnessTextureIndex;
    unsigned int fuzzRoughnessSamplerIndex;

    DirectX::XMUINT4 coatColorChannels;
    unsigned int coatWeightChannel;
    unsigned int coatRoughnessChannel;
    unsigned int coatTexturePad0;

    DirectX::XMUINT4 fuzzColorChannels;
    unsigned int fuzzWeightChannel;
    unsigned int fuzzRoughnessChannel;
    unsigned int fuzzTexturePad0;

    unsigned int coatColorUvSetIndex;
    unsigned int coatWeightUvSetIndex;
    unsigned int coatRoughnessUvSetIndex;
    unsigned int fuzzColorUvSetIndex;

    unsigned int fuzzWeightUvSetIndex;
    unsigned int fuzzRoughnessUvSetIndex;
    unsigned int coatColorStreamingTextureID;
    unsigned int coatWeightStreamingTextureID;
    unsigned int coatRoughnessStreamingTextureID;
    unsigned int fuzzColorStreamingTextureID;
    unsigned int fuzzWeightStreamingTextureID;
    unsigned int fuzzRoughnessStreamingTextureID;
};

// The slab instance row (docs/material/Slab_Implementation_Plan.md P3.1), a fourth per-slot table beside PerMaterialCB,
// PerMaterialEvalCB and PerMaterialOpenPBRCB, indexed by the material slot like them: the materials module's
// materials::gpu::SlabMaterialInfo (Materials/MaterialGpuTypes.h, shared with its HLSL). programId 0 names no program.
using PerMaterialSlabCB = materials::gpu::SlabMaterialInfo;

struct TextureStreamingGPUInfo {
    unsigned int flags;
    unsigned int totalMipCount;
    unsigned int residentTopMip;
    unsigned int residentMipCount;

    unsigned int fullWidth;
    unsigned int fullHeight;

    unsigned int requestedTopMip;
    unsigned int pendingTopMip;
    unsigned int bindingRevisionLo;
    unsigned int bindingRevisionHi;
	unsigned int imageDescriptorIndex;
	unsigned int samplerDescriptorIndex;
};

// One analytic light, as shaders read it (LightInfo in structs.hlsli; evaluated by lightModel.hlsli).
// Point and spot lights fall off as inverse square, bounded below by sourceRadius and windowed to zero at range.
struct LightInfo {
    unsigned int type; // Components::LightType: 0 point, 1 spot, 2 directional.
    float innerConeCos = 1.0f; // Spot: full intensity inside this cone (cosine of the half-angle).
    float outerConeCos = 0.0f; // Spot: zero outside this cone.
    // Directional: first clipmap's slot in DirectionalLightCascadeBuffer. Spot/point: the first page-table slice of its
    // virtual shadow map faces (LocalShadowSelection.h). -1 if none.
    int shadowViewInfoIndex = -1;

    DirectX::XMVECTOR posWorldSpace;
    DirectX::XMVECTOR dirWorldSpace; // Direction light travels: the spot axis, or toward the ground for the sun.
    DirectX::XMVECTOR color; // rgb color, w intensity.

	BoundingSphere boundingSphere; // Point/spot culling bounds (the spot's is its cone's).

    float range = 0.0f; // Point/spot: the distance falloff reaches zero at.
    float sourceRadius = 0.0f; // Point/spot: emitter radius. Bounds the falloff near the light; area for soft shadows.
    float sourceHalfAngleDegrees = 0.0f; // Directional: angular radius of the disc. 0: unset.
    unsigned int shadowCaster = 0u;

    // Bumped whenever this slot is given to a light, so a slot index kept from a past frame can be checked.
    // LightManager owns it: it is stamped on every upload, so callers never set it.
    unsigned int generation = 0u;
    unsigned int pad0 = 0u;
    unsigned int pad1 = 0u;
    unsigned int pad2 = 0u;
};

static_assert(sizeof(LightInfo) == 112, "LightInfo must match the HLSL LightInfo stride.");

// One active light as the light grid culls it (lightCulling.hlsl, Builtin::Light::CullingRecords).
struct LightCullingRecord {
    DirectX::XMFLOAT4 sphere; // View-space centre and radius; negative radius: directional.
    unsigned int lightIndex;
    unsigned int pad[3];
};
static_assert(sizeof(LightCullingRecord) == 32, "LightCullingRecord must match the HLSL stride.");

typedef unsigned int uint;

namespace XeGTAO {
    struct GTAOConstants {
        DirectX::XMUINT2 ViewportSize;
        DirectX::XMFLOAT2 ViewportPixelSize; // .zw == 1.0 / ViewportSize.xy

        DirectX::XMFLOAT2 DepthUnpackConsts; // UNUSED if source depth is linear view depth.
        DirectX::XMFLOAT2 CameraTanHalfFOV;

        DirectX::XMFLOAT2 NDCToViewMul;
        DirectX::XMFLOAT2 NDCToViewAdd;

        DirectX::XMFLOAT2 NDCToViewMul_x_PixelSize;
        float EffectRadius; // world (viewspace) maximum size of the shadow
        float EffectFalloffRange;

        float RadiusMultiplier;
        DirectX::XMFLOAT2 SourceDepthUVScale; // Scale UVs when sampling source depth if texture is padded (e.g. to next power-of-two).
        float Padding0;
        float FinalValuePower;
        float DenoiseBlurBeta;

        float SampleDistributionPower;
        float ThinOccluderCompensation;
        float DepthMIPSamplingOffset;
        int NoiseIndex; // frameIndex % 64 if using TAA or 0 otherwise
    };
}

struct GTAOInfo {
    XeGTAO::GTAOConstants g_GTAOConstants;
};

struct EnvironmentInfo {
	unsigned int cubeMapDescriptorIndex;
    unsigned int prefilteredCubemapDescriptorIndex;
    uint pad[2];
};

// An environment's diffuse lighting as order-2 spherical harmonics, already convolved with the clamped cosine and multiplied by
// the basis constants: irradiance(n) = sum of coefficients[i].rgb * P_i(n), with P = (1, y, z, x, xy, yz, 3z^2 - 1, xz,
// x^2 - y^2). coefficients[0].w is 1 once the environment's SH pass has written them. GPU-written only (EnvironmentSHPass), in
// Builtin::Environment::IrradianceSHBuffer at the environment's index; the CPU never uploads over them.
// brightCone bounds the environment's texels brighter than ENVIRONMENT_BRIGHT_LUMINANCE (structs.hlsli), such as a sun disc
// in the image, which the path tracer samples as a light (pathTracingLights.hlsli): xyz the cone's axis, w 1 - cos of its
// half-angle, 0 when no texel is that bright. brightCdf is the cumulative distribution the path tracer draws directions in that
// cone from (environmentBright.hlsli): 32 x 32 cells of a polar grid over the cone, each weighted by its brightest excess
// luminance times its solid angle, inclusive and normalised. Written by the same pass.
inline constexpr unsigned int kEnvironmentBrightGrid = 32u;
struct EnvironmentSH {
    DirectX::XMFLOAT4 coefficients[9];
    DirectX::XMFLOAT4 brightCone;
    float brightCdf[kEnvironmentBrightGrid * kEnvironmentBrightGrid];
};

struct LPMConstants {
    unsigned int u_ctl[24 * 4];
    unsigned int shoulder;
    unsigned int con;
    unsigned int soft;
    unsigned int con2;
    unsigned int clip;
    unsigned int scaleOnly;
    uint displayMode;
    uint pad;
    DirectX::XMMATRIX inputToOutputMatrix;
};

struct VisibleClusterInfo {
    DirectX::XMUINT2 drawcallIndexAndMeshletIndex; // .x = drawcall index, .y = meshlet local index
    unsigned int pad[2];
};

struct SkinningInstanceGPUInfo {
    // Offset into Builtin::SkeletonResources::BoneTransforms, which stores
    // row-vector inverseBind * animatedGlobal skin matrices.
    uint32_t transformOffsetMatrices = 0;
    // Kept for CPU/debug compatibility; forward skinning no longer reads this in shaders.
    uint32_t invBindOffsetMatrices = 0;
    uint32_t inverseSkinOffsetMatrices = 0;
    uint32_t boneCount = 0;
    uint32_t flags = 0;
    uint32_t pad0 = 0;
    // The packed bone buffer contains ping-pong palettes. Motion-vector
    // reconstruction reads this offset while ordinary skinning reads the
    // current transformOffsetMatrices palette above.
    uint32_t previousTransformOffsetMatrices = 0;
    // Procedural-wind transient slots use this to reject history left behind
    // when an instance-transform slot is recycled for a different placement.
    uint32_t stableSceneId = 0;
	uint32_t boneRemapDescriptor = 0xFFFFFFFFu;
	uint32_t boneRemapOffset = 0u;
	uint32_t sourceBoneCount = 0u;
	uint32_t skeletonLodVariant = 0u;
};
static_assert(sizeof(SkinningInstanceGPUInfo) == 48u);

// Legacy/cache compatibility bit. All current palette buffers use the canonical
// shader-native row-vector layout regardless of this value.
constexpr uint32_t kSkinningInstanceFlagRowVectorSkinMatrix = 1u << 0;
constexpr uint32_t kSkinningInstanceFlagProceduralWindType = 1u << 1;
// Skinning-instance slots at and above this base are transient: a deformation producer (procedural wind) writes an instance's
// transient skeleton at this base plus its transform index. Shaders see it as SKINNING_TRANSIENT_SLOT_BASE (clodHostDeformation.hlsli).
constexpr uint32_t kSkinningTransientSlotBase = 65536u;
constexpr uint32_t kProceduralWindTransientSlotBase = kSkinningTransientSlotBase;

struct SkinnedAssemblyPlacementGPU {
    uint32_t instanceTransformIndex = 0;
    uint32_t skinningTypeSlot = 0xFFFFFFFFu;
    uint32_t stableSceneID = 0;
    uint32_t generation = 0;
    DirectX::XMFLOAT4 localBoundingSphere{};
    float boundsScale = 1.0f;
    uint32_t pad[3]{};
};



enum RootSignatureLayout {
    // RHI/DX12 root-parameter indices for the compact push-constant layout.
    // These are not HLSL register bindings; see the *RootSignatureIndex
    // constants below for the shader-visible binding numbers.
    MiscUintRootParameterIndex = 0,
    ResourceDescriptorIndicesRootParameterIndex = 1,
	IndirectCommandSignatureRootSignatureIndex = 2,
	NumRootSignatureParameters
};

inline constexpr uint32_t MiscUintRootSignatureIndex = 4;
inline constexpr uint32_t ResourceDescriptorIndicesRootSignatureIndex = 5;

// Pass-specific one-off constants (register b4), including float payloads bit-cast on the shader side via asfloat(): the
// module ABI's names for them (ORGModuleServices/Modules/ModuleRootAbi.h), so the renderer's passes and module passes share one
// set of names.
using enum org::modules::abi::MiscUintRootConstant;
inline constexpr uint32_t NumMiscUintRootConstants = org::modules::abi::NumMiscUintRootConstants;

// The renderer's own names for some of the slots.
enum MiscUintRootConstantSlots : uint32_t {
    MiscPerObjectBufferIndex = UintRootConstant19,
    MiscPerMeshBufferIndex = UintRootConstant20,
    MiscPerMeshInstanceBufferIndex = UintRootConstant21,
    // Lighting passes' switches, read by cbuffers.hlsli's GetRoot* accessors.
    MiscShadowingMode = UintRootConstant24, // ShadowingMode (SHADOWING_MODE_*).
    MiscEnablePunctualLights = UintRootConstant25,
    MiscScreenSpaceAOMode = UintRootConstant26, // ScreenSpaceAOMode (SCREEN_SPACE_AO_MODE_*).
    MiscEnableSkybox = UintRootConstant27, // Deferred pass only.
    MiscEnableRayTracedSunShadow = UintRootConstant28, // Deferred pass only.
    MiscDeferredTileListBase = UintRootConstant29, // Deferred pass only: where its tile class starts in ::materials::res::Slab::TileList.
    MiscSpecularIblFourClosureDraw = UintRootConstant29, // Specular IBL pass only: 1 when a third draw lights the 4-closure pixels.
};

enum ResourceDescriptorIndicesRootConstants { // Auto-assigned, do not set manually
    ResourceDescriptorIndex0,
    ResourceDescriptorIndex1,
	ResourceDescriptorIndex2,
	ResourceDescriptorIndex3,
	ResourceDescriptorIndex4,
	ResourceDescriptorIndex5,
	ResourceDescriptorIndex6,
	ResourceDescriptorIndex7,
	ResourceDescriptorIndex8,
	ResourceDescriptorIndex9,
	ResourceDescriptorIndex10,
	ResourceDescriptorIndex11,
	ResourceDescriptorIndex12,
	ResourceDescriptorIndex13,
	ResourceDescriptorIndex14,
	ResourceDescriptorIndex15,
	ResourceDescriptorIndex16,
	ResourceDescriptorIndex17,
	ResourceDescriptorIndex18,
	ResourceDescriptorIndex19,
	ResourceDescriptorIndex20,
	ResourceDescriptorIndex21,
	ResourceDescriptorIndex22,
	ResourceDescriptorIndex23,
	ResourceDescriptorIndex24,
	ResourceDescriptorIndex25,
	ResourceDescriptorIndex26,
	ResourceDescriptorIndex27,
	ResourceDescriptorIndex28,
	ResourceDescriptorIndex29,
	ResourceDescriptorIndex30,
    NumResourceDescriptorIndicesRootConstants
};

// Used for root constants in indirect command signatures.
// You can technically use these as regular root constants as well
enum IndirectCommandSignatureRootConstants {
    IndirectCommandSignatureRootConstant0,
    IndirectCommandSignatureRootConstant1,
    IndirectCommandSignatureRootConstant2,
    IndirectCommandSignatureRootConstant3,
    IndirectCommandSignatureRootConstant4,
    NumIndirectCommandSignatureRootConstants
};
