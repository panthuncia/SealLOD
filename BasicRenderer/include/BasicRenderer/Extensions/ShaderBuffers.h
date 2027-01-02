#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <ORGModuleServices/Modules/ModuleRootAbi.h>
#include <DirectXMath.h>
#include "ThirdParty/meshoptimizer/clusterlod.h"
#include "BasicRenderer/Assets/ClusterLODShaderTypes.h"
#include <ORGClusterLOD/Runtime/CLodGpuTypes.h>
#include <ORGClusterLOD/Runtime/CLodSceneLayouts.h>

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
static_assert(sizeof(CameraInfo) == sizeof(org::clod::CLodCamera), "CLod reads CameraInfo rows as its cameras.");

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
    // receiver settings that followed frameIndex moved to org::vsm::res::Frame.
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
    // OP10.7: 1 while the ray traced subsurface pass runs (RayTracedSubsurfacePass.h): lighting leaves the SUBSURFACE extension's
    // local fallback out of the diffuse (formSurface.hlsli FormSurfaceFoldSubsurface) and the pass adds what enters the medium.
    // Was trailing padding.
    unsigned int subsurfaceRayTraced = 0u;
    // materialTimeSeconds of the frame before, and whether this frame is the first to bind its material program storage: what a
    // displaced surface's motion vector evaluates its program with (materials_program_pixel.hlsli).
    float previousMaterialTimeSeconds = 0.0f;
    unsigned int materialValuesChanged = 0u;
    unsigned int padding[2] = {};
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
static_assert(offsetof(PerFrameCB, subsurfaceRayTraced) == 204, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, previousMaterialTimeSeconds) == 208, "PerFrameCB layout mismatch.");
static_assert(offsetof(PerFrameCB, materialValuesChanged) == 212, "PerFrameCB layout mismatch.");
static_assert(sizeof(PerFrameCB) == 224, "PerFrameCB layout mismatch.");

// Object flags (shared with HLSL OBJECT_FLAG_* defines)
static constexpr unsigned int OBJECT_FLAG_REVERSE_WINDING = 1u << 0;
static constexpr unsigned int OBJECT_FLAG_SKIP_SHADOW_PASS = 1u << 1; // Components::SkipShadowPass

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

// A mesh's material record (Builtin::PerMeshBuffer row): its material's table row, its raster bucket and its routes (CLOD_ROUTE_*,
// MaterialRoutes in MeshDrawWorkload.h). The record behind a palette holds the union of the palette's routes.
// Mesh geometry lives in the mesh's CLod metadata (MeshGeometryInfo on the CPU).
struct PerMeshCB {
    unsigned int materialDataIndex;
    unsigned int rasterBucketIndex;
    unsigned int routes;
};
// A hierarchy root's palette row is a material record: CLod carries its three words (CLodMaterialPaletteEntry::hostWords).
static_assert(sizeof(org::clod::CLodMaterialPaletteEntry) == sizeof(PerMeshCB));
inline org::clod::CLodMaterialPaletteEntry MakeMaterialPaletteEntry(const PerMeshCB& record) {
    org::clod::CLodMaterialPaletteEntry entry;
    entry.hostWords[0] = record.materialDataIndex;
    entry.hostWords[1] = record.rasterBucketIndex;
    entry.hostWords[2] = record.routes;
    return entry;
}
inline PerMeshCB MaterialPaletteRecord(const org::clod::CLodMaterialPaletteEntry& entry) {
    return { entry.hostWords[0], entry.hostWords[1], entry.hostWords[2] };
}

// CLod's mesh template row (ORGClusterLOD/Runtime/CLodSceneLayouts.h).
using PerMeshInstanceCB = org::clod::CLodMeshTemplate;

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
    // Authored with the placement/group transaction, independently of the mesh template and CLod part record that the GPU selects
    // later. No shader reads it.
    uint32_t expectedMeshIdentityLo = 0u;
    uint32_t expectedMeshIdentityHi = 0u;
};
static_assert(sizeof(InstanceDrawRecordCB) == 24u, "InstanceDrawRecordCB must match HLSL InstanceDrawRecordBuffer.");

// A material's data as BasicRenderer builds it (Material::GetData): the description's textures, factors and channels with
// their descriptors, and the host fields. CPU only since Materials_Cutover.md stage 14e: the coverage row is built from it
// (MaterialManager::BuildCoverageRow) and the GPU row from its host fields (MakePerMaterialCB). Content evaluates through its
// program, which binds its own textures and constants.
struct MaterialData {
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
    // The opacity micromap identity of the description's coverage (MaterialCoverage.h: MaterialCoverageOmmIdentity of
    // DescriptionMaterialCoverage), else 0: the coverage row of a material with no content program carries it.
    unsigned int ommIdentity = 0u;
    // KHR_texture_transform, encoded so zero is the identity (BuildMaterialUvTransformGpu in MaterialDescription.h).
    DirectX::XMFLOAT4 uvTransformLinearDelta = { 0.0f, 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT2 uvTransformOffset = { 0.0f, 0.0f };
    // The record flags a program's pixel stores besides surfaceFlags (MaterialManager::CaptureMaterialData): metallic workflow
    // (bit 8), coat (9), fuzz (10), glint (12).
    unsigned int programRecordFlags = 0u;
};

// The material table row (Builtin::PerMaterialDataBuffer; HLSL MaterialInfo in structs.hlsli), indexed by the material slot:
// what hosts read beside a material's program (Materials_Cutover.md stage 14e). The material flags, the opacity micromap
// identity, and the surface identity and record flags the program host stores. Nothing a material evaluates with: a row's
// displacement is its program's (the row record's displacement entry) and a terrain row's terrain set and displacement range
// are its program's instance values (OP7.3).
struct PerMaterialCB {
    unsigned int materialFlags = 0u;
    // CLodOpacityMicromapCache.h's OpacityMicromapIdentity of an alpha-tested material, else 0.
    unsigned int ommIdentity = 0u;
    unsigned int surfaceFlags = 0u;
    unsigned int recordFlags = 0u; // surfaceFlags with MaterialData::programRecordFlags: what a program's pixel stores

    DirectX::XMUINT2 sourceMaterialId = {};
    unsigned int semanticFamily = 0u;
    unsigned int diagnosticReason = 0u;
};
static_assert(sizeof(PerMaterialCB) == 32, "PerMaterialCB must match HLSL MaterialInfo stride.");
static_assert(offsetof(PerMaterialCB, sourceMaterialId) == 16, "PerMaterialCB layout mismatch.");

inline PerMaterialCB MakePerMaterialCB(const MaterialData& data) {
    PerMaterialCB row;
    row.materialFlags = data.materialFlags;
    row.ommIdentity = data.ommIdentity;
    row.surfaceFlags = data.surfaceFlags;
    row.recordFlags = data.surfaceFlags | data.programRecordFlags;
    row.sourceMaterialId = data.sourceMaterialId;
    row.semanticFamily = data.semanticFamily;
    row.diagnosticReason = data.diagnosticReason;
    return row;
}

// A material's coverage (docs/material/Materials_Cutover.md stage 10): the row every alpha test reads (raster, software raster,
// ray any-hit) and the raster flags CLod decides by. Coverage is factor x read 0's channel x read 1's channel at the transformed
// UV, against cutoff. A row bound to a program carries the program's coverage (org::materials::graph::DeriveCoverageRow); any other row
// carries the description's (base colour alpha, opacity alpha). HLSL MaterialCoverageInfo (structs.hlsli).
inline constexpr const char* kPerMaterialCoverageBuffer = "Builtin::PerMaterialCoverageBuffer";
inline constexpr unsigned int kMaterialCoverageReadCountMask = 0x3u;  // reads: read count (0-2)
inline constexpr unsigned int kMaterialCoverageChannelShift = 8u;     // reads: read i's channel at bits 8 + 2i
inline constexpr unsigned int kMaterialCoverageUvSetShift = 16u;      // reads: the UV set the coverage samples, bits 16-19 (OP6.1)
inline constexpr unsigned int kMaterialCoverageUvSetMask = 0xFu;
inline constexpr unsigned int kMaterialCoverageSourceDescription = 0u;
inline constexpr unsigned int kMaterialCoverageSourceProgram = 1u;           // class 0 or 1: the program's coverage
inline constexpr unsigned int kMaterialCoverageSourceProgramProjection = 2u; // class 2 or 3: the class 1 projection
struct PerMaterialCoverageCB {
    unsigned int rasterFlags = 0u; // CLOD_RASTER_FLAG_*: alpha test 1, double-sided 2, ray translucent 4
    unsigned int reads = 0u;
    float factor = 1.0f;
    float cutoff = 0.5f;
    DirectX::XMFLOAT4 uvTransformLinearDelta = { 0.0f, 0.0f, 0.0f, 0.0f }; // as MaterialData's: zero is the identity
    DirectX::XMFLOAT2 uvTransformOffset = { 0.0f, 0.0f };
    // The opacity micromaps baked for this row's coverage (MaterialCoverage.h's MaterialCoverageOmmIdentity), 0 for none.
    unsigned int ommIdentity = 0u;
    unsigned int source = 0u; // kMaterialCoverageSource*: diagnostics only
    DirectX::XMUINT4 read0 = { 0u, 0u, 0u, 0u }; // texture descriptor, sampler descriptor, streaming texture id, 0
    DirectX::XMUINT4 read1 = { 0u, 0u, 0u, 0u };
    // CLOD_RASTER_FLAG_RAY_TRANSLUCENT rows (D166, D168): what a ray crossing the covered surface keeps per face (rgb; 0 for a
    // blended surface that does not transmit), w 1 when it is thick, and then its volume's absorption sigma_a (1/m).
    // w 2: a thin sheet's unscattered light, and then its optical thickness and, in w, its loss toward grazing angles.
    DirectX::XMFLOAT4 rayTransmission = { 0.0f, 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT4 rayAbsorption = { 0.0f, 0.0f, 0.0f, 0.0f };
};
static_assert(sizeof(PerMaterialCoverageCB) == 112, "PerMaterialCoverageCB must match HLSL MaterialCoverageInfo stride.");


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

	org::clod::BoundingSphere boundingSphere; // Point/spot culling bounds (the spot's is its cone's).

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
// brightIrradiance.rgb is the irradiance of that bright part on a surface facing the cone's axis; the coefficients leave it out
// (environmentIrradiance.hlsli), unless the cone is too wide to be one direction, when it is zero.
// brightCone bounds the environment's texels brighter than ENVIRONMENT_BRIGHT_LUMINANCE (structs.hlsli), such as a sun disc
// in the image, which the path tracer samples as a light (pathTracingLights.hlsli): xyz the cone's axis, w 1 - cos of its
// half-angle, 0 when no texel is that bright. brightCdf is the cumulative distribution the path tracer draws directions in that
// cone from (environmentBright.hlsli): 32 x 32 cells of a polar grid over the cone, each weighted by its brightest excess
// luminance times its solid angle, inclusive and normalised. Written by the same pass.
inline constexpr unsigned int kEnvironmentBrightGrid = 32u;
struct EnvironmentSH {
    DirectX::XMFLOAT4 coefficients[9];
    DirectX::XMFLOAT4 brightCone;
    DirectX::XMFLOAT4 brightIrradiance;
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
    // Kept for CPU/debug compatibility; forward skinning no longer reads this in shaders. Of a transient slot: the wind type it was made from.
    uint32_t invBindOffsetMatrices = 0;
    uint32_t inverseSkinOffsetMatrices = 0;
    uint32_t boneCount = 0;
    uint32_t flags = 0;
    // Of a slot procedural wind takes its skeleton from, and of the transient slots it makes of that one: the bits of a float, how far it
    // moves a point (IWindPaletteService::SetWindReach). 0 for others.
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
    // The wind's phase. Unlike stableSceneID it is the same for all parts of one placed object.
    uint32_t phaseSeed = 0;
    // The row of the inverse bind matrix buffer with the transform from the skeleton's space to the object's. 0xFFFFFFFF: the
    // skeleton is in the object's space.
    uint32_t slotTransformIndex = 0xFFFFFFFFu;
    // The skeleton slots of the object, in the record of its first one. An object's records lie one after another in the order of
    // its slots, and its skinning rows follow them.
    uint32_t slotCount = 1u;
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
    MiscDeferredSunShadow = UintRootConstant23, // Deferred pass only: the simple class's sun shadow, a RWTexture2D<float>.
    // Lighting passes' switches, read by cbuffers.hlsli's GetRoot* accessors.
    MiscShadowingMode = UintRootConstant24, // ShadowingMode (SHADOWING_MODE_*).
    MiscEnablePunctualLights = UintRootConstant25,
    MiscScreenSpaceAOMode = UintRootConstant26, // ScreenSpaceAOMode (SCREEN_SPACE_AO_MODE_*).
    MiscEnableSkybox = UintRootConstant27, // Deferred pass only.
    MiscEnableRayTracedSunShadow = UintRootConstant28, // Deferred pass only.
    MiscDeferredTileListBase = UintRootConstant29, // Deferred pass only: where its tile class starts in Builtin::SlabTiles::TileList.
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
