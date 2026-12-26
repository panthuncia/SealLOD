#pragma once

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <DirectXMath.h>
#include <vector>
#include <memory>
#include <string>
#include <cctype>

#include "BasicRenderer/Assets/MaterialBlendState.h"
#include "BasicRenderer/Assets/MaterialGlint.h"
#include "BasicRenderer/Assets/DefaultedOptional.h"

class TextureAsset;

namespace org::materials::skyrim {
    struct ShaderInputs;              // ORGMaterials/Skyrim/SkyrimMaterial.h
    struct CommunityShadersPbrInputs; // ORGMaterials/Skyrim/SkyrimMaterial.h
}

enum class MaterialModel : uint32_t {
    LegacyPreviewSurface = 0,
    OpenPBR = 1,
};

// The content family a description came from (docs/material/Slab_Implementation_Plan.md P5): set by each importer, kept
// through Material::Describe. Append only: the values are reported.
enum class MaterialSourceFamily : uint32_t {
    Unknown = 0,
    GlTF = 1,
    Usd = 2,
    Nif = 3,          // BRNifly / NIF importer
    Assimp = 4,
    SarpProtocol = 5, // SARP's scene protocol materials (MaterialBridge)
    SarpStatic = 6,   // SARP's static scene (AssetBridge)
    SarpTerrain = 7,
    SarpGrass = 8,
    Count = 9,
};

const char* MaterialSourceFamilyName(MaterialSourceFamily family);

enum class ObjectSurfaceSamplingMode : uint32_t {
    None = 0,
    TriplanarStochastic = 1,
    AtlasBakedHeight = 2,
};

// A source texture's colour space as its importer resolved it (USD's sourceColorSpace); Default: the slot's
// semantic default (base colour and emission sRGB, the rest data).
enum class TextureSourceColorSpace : uint8_t { Default, Srgb, Raw };

struct TextureAndConstant {
	TextureAndConstant() = default;
    TextureAndConstant(std::shared_ptr<TextureAsset> tex, float f) : texture(tex), factor(f) {
    }
    TextureAndConstant(std::shared_ptr<TextureAsset> tex, float f, std::vector<uint32_t> ch) : texture(tex), factor(f), channels(std::move(ch)) {
	}
    std::shared_ptr<TextureAsset> texture;  // null if none
    DefaultedOptional<float> factor = DefaultedOptional<float>(1.0f);
	std::vector<uint32_t> channels; // For swizzling texture channels, e.g. R, G, B, A
	uint32_t uvSetIndex = 0;
	std::string uvSetName;
	std::string sourcePath;
	TextureSourceColorSpace sourceColorSpace = TextureSourceColorSpace::Default;
};

struct OpenPBRTextureBindings {
    TextureAndConstant coatColor = {};
    TextureAndConstant coatWeight = {};
    TextureAndConstant coatRoughness = {};
    TextureAndConstant fuzzColor = {};
    TextureAndConstant fuzzWeight = {};
    TextureAndConstant fuzzRoughness = {};
};

// The Skyrim texture set's slots the fixed slots do not hold (OP11.4b), read only by the Skyrim library (MaterialsSkyrim's
// SurfaceInputs): the NIF's slot 2 on a soft-, rim- or back-lit shape that is not a glow map (the soft-light map, Q8's transmission
// colour) and slot 5 (the environment mask, skyrim_envmap's specular weight).
struct SkyrimTextureBindings {
    TextureAndConstant softLight = {};
    TextureAndConstant environmentMask = {};
    TextureAndConstant innerLayer = {}; // slot 6: multilayer parallax's inner layer (OP11.5a)
    TextureAndConstant backlight = {};  // slot 7: a skin's specular map, a back-lit shape's mask (OP11.5a)
};

// A texture a slab program binds beyond the fixed slots and the OpenPBR coat/fuzz textures: published in the material's
// binding span (Slab_Implementation_Plan.md P3.3) under `role`, a value in [8, 32) the program assigns
// (::org::materials::kMaterialBindingRoleFirstAdditional). Streamed like every material texture.
struct MaterialAdditionalTexture {
    std::uint32_t role = 8;
    bool color = false; // loaded as colour (sRGB) rather than data
    TextureAndConstant binding = {};
};

struct OpenPBRMaterialParameters {
    float baseWeight = 1.0f;
    DirectX::XMFLOAT3 baseColor = { 0.8f, 0.8f, 0.8f };
    float baseDiffuseRoughness = 0.0f;
    float baseMetalness = 0.0f;

    float subsurfaceWeight = 0.0f;
    DirectX::XMFLOAT3 subsurfaceColor = { 0.8f, 0.8f, 0.8f };
    float subsurfaceRadius = 1.0f;
    DirectX::XMFLOAT3 subsurfaceRadiusScale = { 1.0f, 0.5f, 0.25f };
    float subsurfaceScatterAnisotropy = 0.0f;

    float specularWeight = 1.0f;
    DirectX::XMFLOAT3 specularColor = { 1.0f, 1.0f, 1.0f };
    float specularRoughness = 0.3f;
    float specularRoughnessAnisotropy = 0.0f;
    float specularIor = 1.5f;
    DirectX::XMFLOAT2 specularAnisotropyRotationCosSin = { 1.0f, 0.0f };

    float coatWeight = 0.0f;
    DirectX::XMFLOAT3 coatColor = { 1.0f, 1.0f, 1.0f };
    float coatRoughness = 0.0f;
    float coatRoughnessAnisotropy = 0.0f;
    float coatIor = 1.6f;
    float coatDarkening = 1.0f;
    DirectX::XMFLOAT2 coatAnisotropyRotationCosSin = { 1.0f, 0.0f };

    float fuzzWeight = 0.0f;
    DirectX::XMFLOAT3 fuzzColor = { 1.0f, 1.0f, 1.0f };
    float fuzzRoughness = 0.5f;

    float transmissionWeight = 0.0f;
    DirectX::XMFLOAT3 transmissionColor = { 1.0f, 1.0f, 1.0f };
    float transmissionDepth = 0.0f;
    DirectX::XMFLOAT3 transmissionScatter = { 0.0f, 0.0f, 0.0f };
    float transmissionScatterAnisotropy = 0.0f;
    float transmissionDispersionScale = 0.0f;
    float transmissionDispersionAbbeNumber = 20.0f;
    // Not OpenPBR's (OpenPBRSurfaceArguments::transmissionThickness): the object's thickness behind a thick transmission in the
    // object's units (metres before its node's scale), for raster's refraction; 0 none given.
    float transmissionThickness = 0.0f;

    float thinFilmWeight = 0.0f;
    float thinFilmThickness = 0.5f;
    float thinFilmIor = 1.4f;

    float emissionLuminance = 0.0f;
    DirectX::XMFLOAT3 emissionColor = { 1.0f, 1.0f, 1.0f };

    float geometryOpacity = 1.0f;
    bool geometryThinWalled = false;
};

// KHR_texture_transform: uv' = T(offset) * R(rotation) * S(scale) * uv. One transform per material, applied to every
// texture slot after its UV set is selected.
struct MaterialUvTransform {
    DirectX::XMFLOAT2 offset = { 0.0f, 0.0f };
    DirectX::XMFLOAT2 scale = { 1.0f, 1.0f };
    float rotation = 0.0f; // radians, KHR_texture_transform semantics
    bool IsIdentity() const { return offset.x == 0.0f && offset.y == 0.0f && scale.x == 1.0f && scale.y == 1.0f && rotation == 0.0f; }
};

// The transform as the material data stores it (MaterialData / PerMaterialCoverageCB uvTransform*): the 2x2 linear part
// minus identity, (m00 - 1, m01, m10, m11 - 1), and the offset, so a zero-initialized material row is the identity.
// Shaders apply u' = u + dot(delta.xy, uv) + offset.x, v' = v + dot(delta.zw, uv) + offset.y. The rotation follows the
// Khronos glTF sample renderer: u' = cos * sx * u + sin * sy * v, v' = -sin * sx * u + cos * sy * v.
inline void BuildMaterialUvTransformGpu(const MaterialUvTransform& transform, DirectX::XMFLOAT4& linearDelta, DirectX::XMFLOAT2& offset) {
    if (transform.IsIdentity()) {
        linearDelta = { 0.0f, 0.0f, 0.0f, 0.0f };
        offset = { 0.0f, 0.0f };
        return;
    }
    const float c = std::cos(transform.rotation);
    const float s = std::sin(transform.rotation);
    linearDelta = { c * transform.scale.x - 1.0f, s * transform.scale.y, -s * transform.scale.x, c * transform.scale.y - 1.0f };
    offset = transform.offset;
}

// A registered closure kind for the material's base (P5b.5; ORGMaterials/MaterialKinds.h): the kind's name (its SLAB_CLOSURE_KIND_
// suffix, e.g. "EXTERNAL_DIFFUSE") and constant parameters it encodes into its 16-byte record. Empty name: the base is a Slab
// closure. A name no module registered renders as a Slab closure (MaterialDescriptionGraph).
struct MaterialExtensionKind {
    std::string name;
    std::vector<float> parameters;
    bool operator==(const MaterialExtensionKind&) const = default;
};

struct MaterialDescription {
    MaterialModel materialModel = MaterialModel::LegacyPreviewSurface;
    std::uint64_t sourceMaterialIdentity = 0;
    std::uint32_t semanticFamily = 0;
    MaterialSourceFamily sourceFamily = MaterialSourceFamily::Unknown;
    std::uint32_t surfaceFlags = 0;
    std::uint32_t diagnosticReason = 0;
    DirectX::XMFLOAT3 resolvedSpecularF0 = { 0.04f, 0.04f, 0.04f };
    DirectX::XMFLOAT3 legacySpecularColor = { 1.0f, 1.0f, 1.0f };
    float legacySpecularStrength = 1.0f;
    float sourceGlossiness = 0.5f;
    std::uint32_t glossToRoughnessConvention = 0;
    std::string name;
    DirectX::XMFLOAT4   diffuseColor = { 1,1,1,1 };
    DirectX::XMFLOAT4   emissiveColor = { 0,0,0,1 };
	float alphaCutoff = 0.5f;
    float heightMapScale = 0.05f;
    float geometricDisplacementMin = 0.0f;
    float geometricDisplacementMax = 0.0f;
	bool negateNormals = false; // Some materials may require this
	bool invertNormalGreen = false; // For OpenGL compatibility
	bool forceDoubleSided = false;
    bool enableGeometricDisplacement = false;
	bool geometricDisplacementOptIn = false;
	bool brniflyVertexAlpha = false;
	bool brniflyZBufferWrite = true;
	bool brniflyDecal = false;
	bool brniflyDynamicDecal = false;
	bool brniflyModelSpaceNormals = false;
	bool heightMapFromBaseColorAlpha = false;
	// How the material's textures repeat, a NIF shader property's TexClampMode: bit 1 set wraps u, bit 0 set wraps v, clear clamps.
	std::uint8_t textureClampMode = 3;
	ObjectSurfaceSamplingMode objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::None;
	bool objectSurfaceUseTriplanarProjection = false;
	bool objectSurfaceUseTripleTapStochastic = false;
	float objectSurfaceTexelDensity = 1.0f;
	std::string staticTextureOverrideSourceName;
	bool forceVoxelMaterial = false;
	BlendState blendState = BlendState::BLEND_STATE_UNKNOWN; // By default, infer from other properties
    TextureAndConstant  baseColor = {};
    TextureAndConstant  metallic = { nullptr, 0.0f };
    TextureAndConstant  roughness = { nullptr, 0.5f };
    TextureAndConstant  emissive = {};
    TextureAndConstant  opacity = { nullptr, 1.0f };
	TextureAndConstant  aoMap = {};
	TextureAndConstant  heightMap = {};
    TextureAndConstant	normal = {};
    OpenPBRMaterialParameters openPBR = {};
    OpenPBRTextureBindings openPBRTextures = {};
    std::vector<MaterialAdditionalTexture> additionalTextures = {};
    SkyrimTextureBindings skyrimTextures = {};
    bool glintEnabled = false;
    MaterialGlint glint = {};
    MaterialUvTransform uvTransform = {};
    MaterialExtensionKind extensionKind = {};
    // The Skyrim library's shader part (OP11.4, W269 retired): what the NIF's or the engine's shader property says (type, flags,
    // lighting attributes), carried with the description through a host's edits so Material::CreateSkyrimShared makes the source
    // with it. Null: none known (the library lowers the surface part alone). Not serialized with the description: the NIF payload
    // and the USD manifest store it in the Skyrim source written beside the description, and set it again on read.
    std::shared_ptr<const org::materials::skyrim::ShaderInputs> skyrimShader;
    // The Skyrim library's raw Community Shaders PBR record (OP11.5b; the block's `pbr` part), carried as skyrimShader is: null
    // without one. Not serialized with the description: the payload and the manifest store it in the Skyrim source.
    std::shared_ptr<const org::materials::skyrim::CommunityShadersPbrInputs> skyrimPbr;
};

// The clamp mode the material's textures are sampled with. A surface projected or offset in object space needs them to repeat.
inline std::uint8_t MaterialTextureClampMode(const MaterialDescription& desc) {
    return desc.objectSurfaceUseTriplanarProjection || desc.objectSurfaceUseTripleTapStochastic ? std::uint8_t{ 3 } : desc.textureClampMode;
}

inline OpenPBRMaterialParameters TranslateLegacyMaterialDescriptionToOpenPBR(const MaterialDescription& desc) {
    OpenPBRMaterialParameters result = {};

    const float baseColorScale = desc.baseColor.factor.Get();
    result.baseColor = {
        desc.diffuseColor.x * baseColorScale,
        desc.diffuseColor.y * baseColorScale,
        desc.diffuseColor.z * baseColorScale,
    };
    result.baseMetalness = std::clamp(desc.metallic.factor.Get(), 0.0f, 1.0f);
    result.specularRoughness = std::clamp(desc.roughness.factor.Get(), 0.0f, 1.0f);
    const float f0Peak = std::clamp(std::max({ desc.resolvedSpecularF0.x,
        desc.resolvedSpecularF0.y, desc.resolvedSpecularF0.z }), 0.0f, 0.9999f);
    if (f0Peak > 0.0f) {
        const float sqrtF0 = std::sqrt(f0Peak);
        result.specularIor = (1.0f + sqrtF0) / std::max(1.0f - sqrtF0, 1.0e-4f);
        result.specularColor = {
            std::clamp(desc.resolvedSpecularF0.x / f0Peak, 0.0f, 1.0f),
            std::clamp(desc.resolvedSpecularF0.y / f0Peak, 0.0f, 1.0f),
            std::clamp(desc.resolvedSpecularF0.z / f0Peak, 0.0f, 1.0f) };
    } else {
        result.specularWeight = 0.0f;
    }

    const float emissiveScale = desc.emissive.factor.Get();
    const DirectX::XMFLOAT3 emissive = {
        desc.emissiveColor.x * emissiveScale,
        desc.emissiveColor.y * emissiveScale,
        desc.emissiveColor.z * emissiveScale,
    };
    const float emissivePeak = std::max({ emissive.x, emissive.y, emissive.z });
    if (emissivePeak > 0.0f) {
        result.emissionLuminance = emissivePeak;
        const float invPeak = 1.0f / emissivePeak;
        result.emissionColor = {
            emissive.x * invPeak,
            emissive.y * invPeak,
            emissive.z * invPeak,
        };
    }

    result.geometryOpacity = std::clamp(desc.diffuseColor.w * desc.opacity.factor.Get(), 0.0f, 1.0f);
    return result;
}

inline OpenPBRMaterialParameters BuildCanonicalOpenPBRMaterial(const MaterialDescription& desc) {
    if (desc.materialModel == MaterialModel::OpenPBR) {
        return desc.openPBR;
    }

    return TranslateLegacyMaterialDescriptionToOpenPBR(desc);
}
