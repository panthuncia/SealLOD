#pragma once

#include <array>
#include <filesystem>
#include <optional>

#include "Assets/Import/USD/USDImportState.h"
#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Assets/Import/MeshPreprocessData.h>

namespace USDLoader {
    struct MaterialTextureBindingEntry {
        const char* inputName;
        TextureAndConstant MaterialDescription::*binding;
    };

    inline constexpr std::array<MaterialTextureBindingEntry, 9> kMaterialTextureBindings = {{
        { "diffuseColor", &MaterialDescription::baseColor },
        { "metallic", &MaterialDescription::metallic },
        { "roughness", &MaterialDescription::roughness },
        { "opacity", &MaterialDescription::opacity },
        { "emissiveColor", &MaterialDescription::emissive },
        { "normal", &MaterialDescription::normal },
        { "displacement", &MaterialDescription::heightMap },
        { "ambientOcclusion", &MaterialDescription::aoMap },
        { "occlusion", &MaterialDescription::aoMap },
    }};

    struct OpenPBRTextureBindingEntry {
        const char* inputName;
        TextureAndConstant OpenPBRTextureBindings::*binding;
    };

    inline constexpr std::array<OpenPBRTextureBindingEntry, 6> kOpenPBRTextureBindings = {{
        { "basecoatcolor", &OpenPBRTextureBindings::coatColor },
        { "basecoatweight", &OpenPBRTextureBindings::coatWeight },
        { "basecoatroughness", &OpenPBRTextureBindings::coatRoughness },
        { "fuzzcolor", &OpenPBRTextureBindings::fuzzColor },
        { "fuzzweight", &OpenPBRTextureBindings::fuzzWeight },
        { "fuzzroughness", &OpenPBRTextureBindings::fuzzRoughness },
    }};

    template <typename Fn>
    void ForEachMaterialTextureBinding(MaterialDescription& desc, Fn&& fn) {
        for (const auto& entry : kMaterialTextureBindings) {
            fn(desc.*(entry.binding));
        }
        for (const auto& entry : kOpenPBRTextureBindings) {
            fn(desc.openPBRTextures.*(entry.binding));
        }
        fn(desc.skyrimTextures.softLight);
        fn(desc.skyrimTextures.environmentMask);
        fn(desc.skyrimTextures.innerLayer);
        fn(desc.skyrimTextures.backlight);
    }

    template <typename Fn>
    void ForEachMaterialTextureBinding(const MaterialDescription& desc, Fn&& fn) {
        for (const auto& entry : kMaterialTextureBindings) {
            fn(desc.*(entry.binding));
        }
        for (const auto& entry : kOpenPBRTextureBindings) {
            fn(desc.openPBRTextures.*(entry.binding));
        }
        fn(desc.skyrimTextures.softLight);
        fn(desc.skyrimTextures.environmentMask);
        fn(desc.skyrimTextures.innerLayer);
        fn(desc.skyrimTextures.backlight);
    }

    bool IsBlack(const DirectX::XMFLOAT4& value);
    bool NormalTextureNeedsReconstructedZ(rhi::Format format);
    void MarkDisplacementEnabled(MaterialDescription& result, float displacementScale);
    // BR_TEST_REYES_ANY_HEIGHT=1 (test only, Material.h): a displaced material's own height map is its object Reyes atlas.
    void ApplyTestReyesAnyHeight(MaterialDescription& desc);
    bool PromoteParallaxHeightSourceFromBaseColor(MaterialDescription& result, const pxr::UsdStageRefPtr& stage, bool loadMaterialTextures);
    std::optional<std::filesystem::path> ResolveTexturePathFromSearchRoots(const std::string& texturePath);
    // preservePackedChannels: keep every channel (a packed map read per channel, as SARP's Community Shaders RMAOS and feature
    // maps; OP11.5b), not the semantic's reduced format.
    std::string BuildUsdTextureCacheKey(const std::string& logicalPath, TextureSemantic semantic, bool preferSRGB,
        NormalMapConvention normalConvention, bool preservePackedChannels = false, bool keepNormalAlpha = false,
        std::uint8_t alphaCoverageReference = 0, std::uint8_t textureClampMode = 3);
    // keepNormalAlpha and alphaCoverageReference: TextureProcessingSettings' (Assets/Texture.h). textureClampMode:
    // MaterialDescription's.
    // The image a texture's logical path resolves to, against the stage and then the texture search roots: a file, or bytes inside a
    // package. Nothing for one that resolves to neither.
    std::optional<br::textures::TextureSource> OpenUsdTextureSource(const std::string& logicalPath, const pxr::UsdStageRefPtr& stage);

    std::shared_ptr<TextureAsset> LoadUsdTextureAsset(const std::string& logicalPath, const pxr::UsdStageRefPtr& stage,
        TextureSemantic semantic, bool preferSRGB, NormalMapConvention normalConvention, bool preservePackedChannels = false,
        bool keepNormalAlpha = false, std::uint8_t alphaCoverageReference = 0, std::uint8_t textureClampMode = 3);
    std::string NormalizeObjectReyesWhitelistPath(std::string_view path);
    bool MaterialUsesWhitelistedTexture(const MaterialDescription& desc,
        const std::vector<std::string>& textureWhitelist);
    bool ObjectReyesAtlasBakedHeightNifListed(const InMemoryStageOptions& stageOptions);
    bool SupportsObjectReyesGeometricDisplacementCandidate(const MaterialDescription& desc);
    bool SupportsPotentialObjectReyesHeightSidecar(const MaterialDescription& desc);
    std::string BuildMaterialTextureSignature(const MaterialDescription& desc);
    void ApplyBrniflyMaterialMetadata(MaterialDescription& result, const pxr::UsdPrim& prim);
    // The Skyrim library's shader part (Materials_Overhaul_Plan.md §11.8, OP11.2b) from BRNifly's metadata on `prim`, the mesh
    // prim ApplyBrniflyMaterialMetadata reads: the shader property's kind, lighting-shader type and flag words, its lighting
    // attributes, the alpha property and the texture set's paths. nullopt when the prim carries no shader or alpha metadata.
    std::optional<org::materials::skyrim::ShaderInputs> ReadBrniflySkyrimShader(const pxr::UsdPrim& prim);
    // A Community Shaders PBR record on `prim` (brnifly:communityShadersPbr, the key names of CS's texture-set JSON; OP11.5b, the
    // demo's fixtures only: BRNifly does not write it), and the description it applies to: the texture set's PBR slots rebound
    // (2 emissive, 5 RMAOS, 6 and 7 the feature maps), the OpenPBR model and MaterialDescription::skyrimPbr.
    std::optional<org::materials::skyrim::CommunityShadersPbrInputs> ReadBrniflyCommunityShadersPbr(const pxr::UsdPrim& prim);
    void ApplyBrniflyCommunityShadersPbr(MaterialDescription& result, const pxr::UsdPrim& prim);
    // `skyrim`: a Skyrim material, whose normal map's alpha is its specular mask.
    void LoadSourcePathTextures(MaterialDescription& result, const pxr::UsdStageRefPtr& stage, bool loadMaterialTextures, bool skyrim = false);
    // The loaded base colour again, its mips keeping their coverage at the material's cutoff, when the material is a cut-out (its
    // alpha test may be the mesh's, known after its textures were requested). Nothing for any other material.
    void KeepCutOutCoverage(MaterialDescription& result, const pxr::UsdStageRefPtr& stage);
    void ProcessMaterial(const pxr::UsdShadeMaterial& material, const pxr::UsdStageRefPtr& stage,
        const InMemoryStageOptions& stageOptions, bool isUSDZ, const std::string& directory,
        bool loadMaterialTextures);
    std::vector<MeshUvSetData> BuildMaterialUvSetDescriptors(const pxr::UsdShadeMaterial& material);
    uint32_t ResolveUvSetIndexForBinding(const TextureAndConstant& binding,
        const std::vector<MeshUvSetData>& uvSets, const std::string& materialPath, const char* slotName);
    std::string BuildResolvedMaterialCacheKey(const std::string& materialPath,
        const MaterialDescription& resolvedDesc);
    std::shared_ptr<Material> ResolveDefaultUsdMaterial(bool forceDoubleSided);
}
