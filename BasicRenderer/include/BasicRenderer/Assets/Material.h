#pragma once

#include <cstdlib>
#include <DirectXMath.h>
#include <string>
#include <array>
#include <unordered_set>
#include <functional>
#include "BasicRenderer/Assets/Texture.h"
#include "BasicRenderer/Assets/MaterialBlendState.h"
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include "BasicRenderer/Pipeline/RenderPhase.h"
#include <BasicRenderer/Assets/MaterialFlags.h>
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Assets/MaterialTextureStreaming.h"
#include "../../../generated/BuiltinRenderPasses.h"
#include "BasicRenderer/Assets/TechniqueDescriptor.h"

class TextureFactory;

struct TransparencyPick { bool isTransparent = false; bool masked = false; };

// Descriptor indices of the neutral textures a material binds for a texture that has no published image yet
// (MaterialManager owns them). A shader that samples that texture before its image arrives then reads a neutral value,
// never whatever resource happens to own descriptor 0. A streamed texture still resolves its published image through
// its streaming table row; the fallback is only its direct descriptor.
struct MaterialTextureFallbacks {
    static constexpr uint32_t kUnset = 0xffffffffu;
    uint32_t white = kUnset;      // (1, 1, 1, 1): the factor alone, as for a material without the texture
    uint32_t flatNormal = kUnset; // (0.5, 0.5, 1, 0.5): +Z for RGB, RG and alpha-green normal packings
    bool Valid() const { return white != kUnset && flatNormal != kUnset; }
};

inline bool HasMaterialTextureBinding(const TextureAndConstant& binding) {
    return binding.texture != nullptr || !binding.sourcePath.empty();
}

inline uint32_t PickForwardUvSetCount(const MaterialDescription& d) {
    uint32_t count = 0u;
    const auto includeBinding = [&count](const TextureAndConstant& binding) {
        if (HasMaterialTextureBinding(binding)) {
            count = (std::max)(count, binding.uvSetIndex + 1u);
        }
    };
    includeBinding(d.baseColor);
    includeBinding(d.normal);
    includeBinding(d.aoMap);
    includeBinding(d.heightMap);
    includeBinding(d.metallic);
    includeBinding(d.roughness);
    includeBinding(d.emissive);
    includeBinding(d.opacity);
    includeBinding(d.openPBRTextures.coatColor);
    includeBinding(d.openPBRTextures.coatWeight);
    includeBinding(d.openPBRTextures.coatRoughness);
    includeBinding(d.openPBRTextures.fuzzColor);
    includeBinding(d.openPBRTextures.fuzzWeight);
    includeBinding(d.openPBRTextures.fuzzRoughness);
    if (d.glintEnabled) {
        count = (std::max)(count, 1u); // a glint reads UV set 0 where the base colour binds none (GetGlintUvSample)
    }
    return (std::min)(count, 8u);
}

inline TransparencyPick PickTransparency(const MaterialDescription& d) {
    TransparencyPick t{};
    const bool hasOpacityTex = HasMaterialTextureBinding(d.opacity);
    const bool explicitBlend = (d.blendState == BlendState::BLEND_STATE_BLEND);
    const bool alphaFactor = (d.opacity.factor.Get() < 1.0f);

    t.isTransparent = hasOpacityTex || explicitBlend || alphaFactor || d.blendState == BlendState::BLEND_STATE_MASK;
    if (!t.isTransparent) return t;

    // Heuristic: prefer masked if alphaCutoff provided and we have an alpha-carrying tex
    const bool cutoff = (d.alphaCutoff > 0.0f);
    const bool hasAlphaCandidate = hasOpacityTex || HasMaterialTextureBinding(d.baseColor);
    t.masked = ((!explicitBlend) && cutoff && hasAlphaCandidate) || d.blendState == BlendState::BLEND_STATE_MASK;
    return t;
}

inline bool PickDescriptionDoubleSided(const MaterialDescription& d) {
    return d.forceDoubleSided ||
        (d.baseColor.texture && !d.baseColor.texture->Meta().alphaIsAllOpaque) ||
        d.opacity.factor.Get() < 1.0f;
}

inline bool HasMaterialHeightBinding(const MaterialDescription& d) {
    return d.heightMap.texture != nullptr || !d.heightMap.sourcePath.empty();
}

// BR_TEST_REYES_ANY_HEIGHT=1 (test only, docs/material/Materials_Cutover.md stages 3f and 4c): the USD importer takes a displaced
// material's own height map as its object Reyes atlas, in the map's UV set (USDGeometryConversion.cpp ResolveMaterialForMesh):
// the opt-in, AtlasBakedHeight and the atlas UV set name, the route SARP's and the NIF bake's atlas materials take, without the
// bake. Lets a synthetic scene (a USD material whose displacement is a texture) exercise object Reyes. BasicRenderer scenes are
// in metres: set objectReyesDisplacementScale to 1 (its default, 500, is for Skyrim units and throws a metre-sized panel out of
// view).
inline bool TestReyesAnyHeight() {
    static const bool on = [] {
        char* value = nullptr;
        size_t length = 0;
        const bool set = _dupenv_s(&value, &length, "BR_TEST_REYES_ANY_HEIGHT") == 0 && value != nullptr && value[0] == '1';
        free(value);
        return set;
    }();
    return on;
}

inline bool SupportsObjectReyesGeometricDisplacement(const MaterialDescription& d) {
    const bool hasBakedAtlasHeight =
        d.objectSurfaceSamplingMode == ObjectSurfaceSamplingMode::AtlasBakedHeight &&
        d.heightMap.uvSetName == "__object_reyes_atlas_height";
    return d.enableGeometricDisplacement &&
        d.geometricDisplacementOptIn &&
        hasBakedAtlasHeight &&
        HasMaterialHeightBinding(d) &&
        !d.heightMapFromBaseColorAlpha &&
        (d.heightMap.channels.empty() || d.heightMap.channels[0] == 0u);
}

// Object triplanar stochastic sampling: the runtime flag (MATERIAL_OBJECT_TRIPLANAR_STOCHASTIC) and the compile flag
// (MaterialCompileObjectTriplanar) both come from here, since material evaluation compiles only the one sampling path.
inline bool UsesObjectTriplanarStochastic(const MaterialDescription& d) {
    return d.objectSurfaceSamplingMode == ObjectSurfaceSamplingMode::TriplanarStochastic ||
        (d.objectSurfaceUseTriplanarProjection && d.objectSurfaceUseTripleTapStochastic);
}

// Model-space normal maps: the runtime flag (MATERIAL_OBJECT_SPACE_NORMAL_MAP) and the compile flag
// (MaterialCompileObjectSpaceNormalMap) both come from here.
inline bool UsesObjectSpaceNormalMap(const MaterialDescription& d) {
    return d.normal.texture != nullptr && d.brniflyModelSpaceNormals;
}

// True when the material's bound textures sample more than one UV set. Material evaluation compiles a one-UV-set path for
// the rest (MaterialCompileMultipleUvSets clear -> MATERIAL_EVAL_SINGLE_UV_SET), which reads its UV cache with constant
// indices. The slots match the eval shader's: the core textures, the height map (base colour's set when it is base alpha)
// and the OpenPBR coat and fuzz textures.
inline bool SamplesMultipleUvSets(const MaterialDescription& d) {
    bool any = false;
    uint32_t first = 0;
    bool multiple = false;
    const auto visit = [&](bool bound, uint32_t uvSetIndex) {
        if (!bound) return;
        if (!any) { any = true; first = uvSetIndex; }
        else if (uvSetIndex != first) multiple = true;
    };
    for (const TextureAndConstant* binding : { &d.baseColor, &d.normal, &d.metallic, &d.roughness, &d.aoMap, &d.emissive, &d.opacity,
             &d.openPBRTextures.coatColor, &d.openPBRTextures.coatWeight, &d.openPBRTextures.coatRoughness,
             &d.openPBRTextures.fuzzColor, &d.openPBRTextures.fuzzWeight, &d.openPBRTextures.fuzzRoughness }) {
        visit(HasMaterialTextureBinding(*binding), binding->uvSetIndex);
    }
    visit(HasMaterialHeightBinding(d), d.heightMap.uvSetIndex);
    return multiple;
}

// How each live material renders (docs/material/Slab_Implementation_Plan.md P5, P5b.3): every material is a slab; one whose
// program no material-evaluation template writes renders as one slab of its base (Single). Counted per content family by
// GetMaterialBackendStats.
struct MaterialBackendFamilyStats {
    uint32_t slab = 0;            // rendered as its lowered program
    uint32_t fallbackSingle = 0;  // no evaluation template writes the program (a mix); rendered as Single
};
struct MaterialBackendStats {
    MaterialBackendFamilyStats families[static_cast<size_t>(MaterialSourceFamily::Count)];
};
MaterialBackendStats GetMaterialBackendStats();

// The technique a description renders with: passes, raster flags and compile flags (the compile flags' slab template
// included). Defined in Material.cpp, which owns the slab lowering.
TechniqueDescriptor PickTechnique(const MaterialDescription& d);

class Material {
public:
    // An importer's material, tagged with the content family it came from (GetMaterialBackendStats).
    static std::shared_ptr<Material> CreateShared(const MaterialDescription& desc, MaterialSourceFamily family) {
        MaterialDescription tagged = desc;
        tagged.sourceFamily = family;
        return CreateShared(tagged);
    }
    static std::shared_ptr<Material> CreateShared(const MaterialDescription& desc) {
        // Test switch (Materials_Cutover.md stage 4g): BR_TEST_GLINT_ALL=<density> gives every material a glint of that
        // density, on the fixed path and in programs alike, so content without glints checks the glint footprint.
        static const float forcedGlintDensity = [] {
            char* value = nullptr;
            size_t length = 0;
            float density = 0.0f;
            if (_dupenv_s(&value, &length, "BR_TEST_GLINT_ALL") == 0 && value != nullptr) density = std::strtof(value, nullptr);
            free(value);
            return density;
        }();
        if (forcedGlintDensity > 0.0f && !desc.glintEnabled) {
            MaterialDescription forced = desc;
            forced.glintEnabled = true;
            forced.glint.density = forcedGlintDensity;
            return CreateShared(forced);
        }
        uint32_t materialFlags = 0;
        uint32_t psoFlags = 0;
        OpenPBRMaterialParameters canonicalOpenPBR = BuildCanonicalOpenPBRMaterial(desc);
        const auto transparency = PickTransparency(desc);
        materialFlags |= MaterialFlags::MATERIAL_PBR; // TODO: Non-PBR materials
        if (transparency.masked) {
            materialFlags |= MaterialFlags::MATERIAL_ALPHA_TEST;
        }
        if (desc.baseColor.texture) {
            if (!desc.baseColor.texture->Meta().alphaIsAllOpaque) {
                materialFlags |= MaterialFlags::MATERIAL_DOUBLE_SIDED;
            }
            materialFlags |= MaterialFlags::MATERIAL_BASE_COLOR_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.metallic.texture) {
            materialFlags |= MaterialFlags::MATERIAL_PBR | MaterialFlags::MATERIAL_METALLIC_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.roughness.texture) {
            materialFlags |= MaterialFlags::MATERIAL_PBR | MaterialFlags::MATERIAL_ROUGHNESS_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.emissive.texture) {
            materialFlags |= MaterialFlags::MATERIAL_EMISSIVE_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.normal.texture) {
            materialFlags |= MaterialFlags::MATERIAL_NORMAL_MAP | MaterialFlags::MATERIAL_TEXTURED;
            if (UsesObjectSpaceNormalMap(desc)) {
                materialFlags |= MaterialFlags::MATERIAL_OBJECT_SPACE_NORMAL_MAP;
            }
        }
        if (desc.heightMapFromBaseColorAlpha && desc.baseColor.texture) {
            materialFlags |= MaterialFlags::MATERIAL_PARALLAX | MaterialFlags::MATERIAL_TEXTURED | MaterialFlags::MATERIAL_HEIGHT_FROM_BASE_ALPHA;
        }
        if (HasMaterialHeightBinding(desc)) {
            materialFlags |= MaterialFlags::MATERIAL_PARALLAX | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (SupportsObjectReyesGeometricDisplacement(desc)) {
            materialFlags |= MaterialFlags::MATERIAL_GEOMETRIC_DISPLACEMENT;
        }
        if (UsesObjectTriplanarStochastic(desc)) {
            materialFlags |= MaterialFlags::MATERIAL_OBJECT_TRIPLANAR_STOCHASTIC;
        }
        auto diffuseColor = desc.diffuseColor;
        auto emissiveColor = desc.emissiveColor;
        if (desc.opacity.texture) { // TODO: How can we tell if this should be used as a mask or as a blend?
            materialFlags |= MaterialFlags::MATERIAL_OPACITY_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.opacity.factor.Get() < 1.0f) {
            materialFlags |= MaterialFlags::MATERIAL_DOUBLE_SIDED;
            diffuseColor.w = desc.opacity.factor.Get(); // Use opacity factor as alpha
        }
        if (desc.forceDoubleSided) {
            materialFlags |= MaterialFlags::MATERIAL_DOUBLE_SIDED;
        }
        if (desc.openPBRTextures.coatColor.texture ||
            desc.openPBRTextures.coatWeight.texture ||
            desc.openPBRTextures.coatRoughness.texture ||
            desc.openPBRTextures.fuzzColor.texture ||
            desc.openPBRTextures.fuzzWeight.texture ||
            desc.openPBRTextures.fuzzRoughness.texture) {
            materialFlags |= MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.negateNormals) {
            materialFlags |= MaterialFlags::MATERIAL_NEGATE_NORMALS;
        }
        if (desc.invertNormalGreen) {
            materialFlags |= MaterialFlags::MATERIAL_INVERT_NORMAL_GREEN;
        }
        const float emissiveScalar = desc.emissive.factor.Get();
        emissiveColor.x *= emissiveScalar;
        emissiveColor.y *= emissiveScalar;
        emissiveColor.z *= emissiveScalar;
		TechniqueDescriptor technique = PickTechnique(desc);

        auto material = CreateShared(
            desc.name,
            static_cast<MaterialFlags>(materialFlags),
            static_cast<PSOFlags>(psoFlags),
            desc.baseColor.texture,
            desc.normal.texture,
            desc.aoMap.texture,
            desc.heightMapFromBaseColorAlpha && !desc.heightMap.texture ? desc.baseColor.texture : desc.heightMap.texture,
            desc.metallic.texture,
            desc.roughness.texture,
            desc.emissive.texture,
            desc.opacity.texture,
            desc.metallic.factor.Get(),
            desc.roughness.factor.Get(),
            diffuseColor,
            emissiveColor,
            desc.baseColor.channels,
            desc.normal.channels,
            desc.aoMap.channels,
            desc.heightMapFromBaseColorAlpha && !desc.heightMap.texture ? std::vector<uint32_t>{ 3u } : desc.heightMap.channels,
            desc.metallic.channels,
            desc.roughness.channels,
            desc.emissive.channels,
            desc.baseColor.uvSetIndex,
            desc.normal.uvSetIndex,
            desc.aoMap.uvSetIndex,
            desc.heightMapFromBaseColorAlpha && !desc.heightMap.texture ? desc.baseColor.uvSetIndex : desc.heightMap.uvSetIndex,
            desc.metallic.uvSetIndex,
            desc.roughness.uvSetIndex,
            desc.emissive.uvSetIndex,
            desc.opacity.uvSetIndex,
			desc.heightMapScale,
			desc.geometricDisplacementMin,
			desc.geometricDisplacementMax,
			desc.enableGeometricDisplacement,
            technique,
            canonicalOpenPBR,
            desc.openPBRTextures,
            desc.alphaCutoff,
            desc.brniflyVertexAlpha,
            desc.brniflyZBufferWrite,
            desc.brniflyDecal,
            desc.brniflyDynamicDecal,
            desc.brniflyModelSpaceNormals
        );
        material->m_materialModel = desc.materialModel;
        material->m_materialData.sourceMaterialId = {
            static_cast<std::uint32_t>(desc.sourceMaterialIdentity),
            static_cast<std::uint32_t>(desc.sourceMaterialIdentity >> 32u)
        };
        material->m_materialData.semanticFamily = desc.semanticFamily;
        material->m_materialData.surfaceFlags = desc.surfaceFlags;
        material->m_materialData.diagnosticReason = desc.diagnosticReason;
        material->m_diagnosticReason = desc.diagnosticReason;
        material->m_materialData.glintEnabled = desc.glintEnabled ? 1u : 0u;
        material->m_materialData.glintParameters = PackMaterialGlint(desc.glint);
        material->m_geometricDisplacementOptIn = desc.geometricDisplacementOptIn;
        material->m_materialData.objectSurfaceSamplingMode = static_cast<uint32_t>(desc.objectSurfaceSamplingMode);
        material->m_materialData.objectSurfaceTexelDensity = std::max(desc.objectSurfaceTexelDensity, 1.0e-6f);
        material->m_staticTextureOverrideSourceName = desc.staticTextureOverrideSourceName;
        material->SetUvTransform(desc.uvTransform);
        material->m_extensionKind = desc.extensionKind;
        material->SetLogicalTextureSourcePaths(desc);
        material->m_additionalTextures = desc.additionalTextures;
        material->RecordBackend(desc);
        return material;
    }
    ~Material();
    // Sets the material's slab row and counts it in GetMaterialBackendStats while it lives (CreateShared from a description
    // calls it).
    void RecordBackend(const MaterialDescription& desc);

    void SetHeightmap(std::shared_ptr<TextureAsset> heightmap);
    void SetTextureScale(float scale);
    void SetHeightmapScale(float scale);
    void SetCompileFlagsID(uint32_t id);
    void SetOpenPBRMaterialDataIndex(uint32_t index);
    void MergeReyesUvDensity(DirectX::XMFLOAT2 density);
    DirectX::XMFLOAT2 GetReyesUvDensity() const { return m_materialData.reyesUvDensity; }
    void SetTerrainSetIndex(uint32_t index, bool terrainParallaxCapable = false);
    void SetRasterBucketIndex(uint32_t index);
    // KHR_texture_transform for every texture slot. A non-identity transform drops the material's opacity micromaps:
    // the offline bake samples alpha by the untransformed mesh UV.
    void SetUvTransform(const MaterialUvTransform& transform);
    MaterialUvTransform const& GetUvTransform() const { return m_uvTransform; }
    // Sets the base colour (rgb; the factor's alpha stays) in the material's rows, the OpenPBR row's included. The technique,
    // compile-flags slot and raster bucket are left alone, so no pipeline is built (Slab_Implementation_Plan.md P1.7). Called on
    // the material acceptance domain: MaterialManager::EditMaterialBaseColor.
    void SetBaseColor(DirectX::XMFLOAT3 color);
    std::string const& GetName() const { return m_name; }
    PSOFlags GetPSOFlags() const { return m_psoFlags; }
    MaterialFlags GetMaterialFlags() const { return static_cast<MaterialFlags>(m_materialData.materialFlags); }
    static std::shared_ptr<Material> GetDefaultMaterial();
    TechniqueDescriptor const& Technique() const { return m_technique; }
    OpenPBRMaterialParameters const& GetOpenPBRMaterial() const { return m_openPBRMaterial; }
    OpenPBRTextureBindings const& GetOpenPBRTextures() const { return m_openPBRTextures; }
    std::vector<MaterialAdditionalTexture> const& GetAdditionalTextures() const { return m_additionalTextures; }
    bool BrniflyVertexAlpha() const { return m_brniflyVertexAlpha; }
    bool BrniflyZBufferWrite() const { return m_brniflyZBufferWrite; }
    bool BrniflyDecal() const { return m_brniflyDecal; }
    bool BrniflyDynamicDecal() const { return m_brniflyDynamicDecal; }
    bool BrniflyModelSpaceNormals() const { return m_brniflyModelSpaceNormals; }
    MaterialDescription ToCacheDescription() const;
    void SetLogicalTextureSourcePaths(const MaterialDescription& desc);
    static void DestroyDefaultMaterial() {
        defaultMaterial.reset();
    }
    uint32_t GetMaterialID() const { return m_materialID; }
    uint32_t GetDiagnosticReason() const { return m_diagnosticReason; }
    PerMaterialCB const& GetData() const { return m_materialData; }
    // The slab instance row, without its program id (BuildSlabMaterialRow).
    PerMaterialSlabCB const& GetSlabRow() const { return m_slabRow; }
    // The description the material was created from (RecordBackend), kept for content programs (docs/material/
    // Materials_Cutover.md stage 2); null for a material made another way. SetBaseColor keeps it current.
    std::shared_ptr<const MaterialDescription> GetProgramSource() const { return m_programSource; }
    bool IsObjectReyesAtlasHeightMaterial() const {
        return m_materialData.objectSurfaceSamplingMode == static_cast<uint32_t>(ObjectSurfaceSamplingMode::AtlasBakedHeight);
    }
    std::shared_ptr<TextureAsset> GetHeightMapTexture() const { return m_heightMap; }
    // The alpha test's textures, for the offline opacity micromap bake. Null when the material has none.
    std::shared_ptr<TextureAsset> GetBaseColorTexture() const { return m_baseColorTexture; }
    std::shared_ptr<TextureAsset> GetOpacityTexture() const { return m_opacityTexture; }
    // Rebuilds the material's descriptor tuple. A texture without a published image binds its fallback.
    void RefreshTextureBindings(org::runtime::IDescriptorService* descriptorService, const MaterialTextureFallbacks& fallbacks);
    void ForEachReferencedTexture(const std::function<void(const std::shared_ptr<TextureAsset>&)>& visitor) const;
private:
	// Starts at 1: material ID 0 means "no material" (MaterialManager::ReserveMaterialUsage rejects it).
	inline static std::atomic<uint32_t> globalMaterialCount{ 1 };
	const uint32_t m_materialID = globalMaterialCount.fetch_add(1, std::memory_order_relaxed);
    uint32_t m_diagnosticReason = 0;

    std::string m_name;
    std::shared_ptr<TextureAsset> m_baseColorTexture;
    std::shared_ptr<TextureAsset> m_normalTexture;
    std::shared_ptr<TextureAsset> m_aoMap;
    std::shared_ptr<TextureAsset> m_heightMap;
    std::shared_ptr<TextureAsset> m_roughnessTexture;
    std::shared_ptr<TextureAsset> m_metallicTexture;
    std::shared_ptr<TextureAsset> m_emissiveTexture;
    std::shared_ptr<TextureAsset> m_opacityTexture;
    std::string m_baseColorSourcePath;
    std::string m_normalSourcePath;
    std::string m_aoSourcePath;
    std::string m_heightSourcePath;
    std::string m_roughnessSourcePath;
    std::string m_metallicSourcePath;
    std::string m_emissiveSourcePath;
    std::string m_opacitySourcePath;
    std::vector<uint32_t> m_baseColorChannels;
    std::vector<uint32_t> m_normalChannels;
    std::vector<uint32_t> m_aoChannel;
    std::vector<uint32_t> m_heightChannel;
    std::vector<uint32_t> m_metallicChannel;
    std::vector<uint32_t> m_roughnessChannel;
    std::vector<uint32_t> m_emissiveChannels;
    uint32_t m_baseColorUvSetIndex = 0;
    uint32_t m_normalUvSetIndex = 0;
    uint32_t m_aoUvSetIndex = 0;
    uint32_t m_heightUvSetIndex = 0;
    uint32_t m_metallicUvSetIndex = 0;
    uint32_t m_roughnessUvSetIndex = 0;
    uint32_t m_emissiveUvSetIndex = 0;
    uint32_t m_opacityUvSetIndex = 0;
    float m_metallicFactor;
    float m_roughnessFactor;
    DirectX::XMFLOAT4 m_baseColorFactor;
    DirectX::XMFLOAT4 m_emissiveFactor;
    PerMaterialCB m_materialData = { 0 };
    PerMaterialSlabCB m_slabRow = {};
    PSOFlags m_psoFlags;
    TechniqueDescriptor m_technique;
    MaterialModel m_materialModel = MaterialModel::LegacyPreviewSurface;
    MaterialSourceFamily m_sourceFamily = MaterialSourceFamily::Unknown;
    // RecordBackend's entry: which counters this material holds (kNotRecorded until then).
    static constexpr uint32_t kNotRecorded = 0xffffffffu;
    uint32_t m_backendCategory = kNotRecorded;
    std::shared_ptr<const MaterialDescription> m_programSource;
    OpenPBRMaterialParameters m_openPBRMaterial = {};
    OpenPBRTextureBindings m_openPBRTextures = {};
    std::vector<MaterialAdditionalTexture> m_additionalTextures;
    bool m_brniflyVertexAlpha = false;
    bool m_brniflyZBufferWrite = true;
    bool m_brniflyDecal = false;
    bool m_brniflyDynamicDecal = false;
    bool m_brniflyModelSpaceNormals = false;
    bool m_geometricDisplacementOptIn = false;
    std::string m_staticTextureOverrideSourceName;
    MaterialUvTransform m_uvTransform = {};
    MaterialExtensionKind m_extensionKind = {}; // the base's registered closure kind (P5b.5), kept for the description
    Material(const std::string& name,
        MaterialFlags materialFlags, PSOFlags psoFlags);

    Material(const std::string& name,
        MaterialFlags materialFlags, PSOFlags psoFlags,
        std::shared_ptr<TextureAsset> baseColorTexture,
        std::shared_ptr<TextureAsset> normalTexture,
        std::shared_ptr<TextureAsset> aoMap,
        std::shared_ptr<TextureAsset> heightMap,
        std::shared_ptr<TextureAsset> metallicTexture,
        std::shared_ptr<TextureAsset> m_roughnessTexture,
        std::shared_ptr<TextureAsset> emissiveTexture,
        std::shared_ptr<TextureAsset> opacityTexture,
        float metallicFactor,
        float roughnessFactor,
        DirectX::XMFLOAT4 baseColorFactor,
        DirectX::XMFLOAT4 emissiveFactor,
        std::vector<uint32_t> baseColorChannels,
        std::vector<uint32_t> normalChannels,
        std::vector<uint32_t> aoChannel,
        std::vector<uint32_t> heightChannel,
        std::vector<uint32_t> metallicChannel,
        std::vector<uint32_t> roughnessChannel,
        std::vector<uint32_t> emissiveChannels,
        uint32_t baseColorUvSetIndex,
        uint32_t normalUvSetIndex,
        uint32_t aoUvSetIndex,
        uint32_t heightUvSetIndex,
        uint32_t metallicUvSetIndex,
        uint32_t roughnessUvSetIndex,
        uint32_t emissiveUvSetIndex,
        uint32_t opacityUvSetIndex,
		float heightMapScale,
		float geometricDisplacementMin,
		float geometricDisplacementMax,
		bool geometricDisplacementEnabled,
        TechniqueDescriptor technique,
        OpenPBRMaterialParameters openPBRMaterial,
        OpenPBRTextureBindings openPBRTextures,
        float alphaCutoff,
        bool brniflyVertexAlpha,
        bool brniflyZBufferWrite,
        bool brniflyDecal,
        bool brniflyDynamicDecal,
        bool brniflyModelSpaceNormals);

    static std::shared_ptr<Material> CreateShared(const std::string& name,
        MaterialFlags materialFlags, PSOFlags psoFlags,
        std::shared_ptr<TextureAsset> baseColorTexture,
        std::shared_ptr<TextureAsset> normalTexture,
        std::shared_ptr<TextureAsset> aoMap,
        std::shared_ptr<TextureAsset> heightMap,
        std::shared_ptr<TextureAsset> metallicTexture,
        std::shared_ptr<TextureAsset> roughnessTexture,
        std::shared_ptr<TextureAsset> emissiveTexture,
        std::shared_ptr<TextureAsset> opacityTexture,
        float metallicFactor,
        float roughnessFactor,
        DirectX::XMFLOAT4 baseColorFactor,
        DirectX::XMFLOAT4 emissiveFactor,
        std::vector<uint32_t> baseColorChannels,
        std::vector<uint32_t> normalChannels,
        std::vector<uint32_t> aoChannel,
        std::vector<uint32_t> heightChannel,
        std::vector<uint32_t> metallicChannel,
        std::vector<uint32_t> roughnessChannel,
        std::vector<uint32_t> emissiveChannels,
        uint32_t baseColorUvSetIndex,
        uint32_t normalUvSetIndex,
        uint32_t aoUvSetIndex,
        uint32_t heightUvSetIndex,
        uint32_t metallicUvSetIndex,
        uint32_t roughnessUvSetIndex,
        uint32_t emissiveUvSetIndex,
        uint32_t opacityUvSetIndex,
		float heightMapScale,
		float geometricDisplacementMin,
		float geometricDisplacementMax,
		bool geometricDisplacementEnabled,
        TechniqueDescriptor technique,
        OpenPBRMaterialParameters openPBRMaterial,
        OpenPBRTextureBindings openPBRTextures,
        float alphaCutoff,
        bool brniflyVertexAlpha,
        bool brniflyZBufferWrite,
        bool brniflyDecal,
        bool brniflyDynamicDecal,
        bool brniflyModelSpaceNormals) {
        return std::shared_ptr<Material>(new Material(name, materialFlags, psoFlags,
            baseColorTexture, normalTexture, aoMap, heightMap,
            metallicTexture, roughnessTexture, emissiveTexture, opacityTexture,
            metallicFactor, roughnessFactor, baseColorFactor, emissiveFactor,
            baseColorChannels, normalChannels, aoChannel, heightChannel,
            metallicChannel, roughnessChannel, emissiveChannels,
            baseColorUvSetIndex, normalUvSetIndex, aoUvSetIndex, heightUvSetIndex,
			metallicUvSetIndex, roughnessUvSetIndex, emissiveUvSetIndex, opacityUvSetIndex,
			heightMapScale, geometricDisplacementMin, geometricDisplacementMax, geometricDisplacementEnabled,
            technique,
            openPBRMaterial,
            openPBRTextures,
            alphaCutoff,
            brniflyVertexAlpha,
            brniflyZBufferWrite,
            brniflyDecal,
            brniflyDynamicDecal,
            brniflyModelSpaceNormals));
    }

    inline static std::shared_ptr<Material> defaultMaterial;
};
