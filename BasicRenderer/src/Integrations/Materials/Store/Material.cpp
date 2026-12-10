#include <stdexcept>
#include "BasicRenderer/Assets/Material.h"
#include "Assets/Textures/TextureFactory.h"
#include "Runtime/Resources/ResourceManager.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>
#include <spdlog/spdlog.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include "Utilities/Utilities.h"
#include <BasicRenderer/Assets/MaterialFlags.h>
#include <BasicRenderer/Assets/Import/CLodOpacityMicromapCache.h>
#include "Resources/PixelBuffer.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Integrations/Materials/MaterialDescriptionLowering.h"
#include "Integrations/Materials/Store/MaterialSlabRow.h"
#include <Materials/MaterialPrograms.h>

namespace {
    // Live materials per content family (GetMaterialBackendStats), counted by the materials module's program model.
    materials::BackendStats& Backends() {
        static materials::BackendStats stats;
        return stats;
    }
    uint32_t FamilyIndex(MaterialSourceFamily family) {
        static_assert(static_cast<uint32_t>(MaterialSourceFamily::Count) <= materials::kMaxFamilies);
        const uint32_t index = static_cast<uint32_t>(family);
        return index < static_cast<uint32_t>(MaterialSourceFamily::Count) ? index : 0u;
    }
    // Every material is a slab (P5b.3, P5b.4): one material evaluation writes and every lighting path reads. The module selects
    // what evaluation writes for the lowered program (materials::LowerProgram).
    materials::ProgramSelection SelectSlab(const MaterialDescription& d) {
        return materials::LowerProgram(br::materials::LowerMaterialDescription(d).graph);
    }
} // namespace

const char* MaterialSourceFamilyName(MaterialSourceFamily family) {
    switch (family) {
    case MaterialSourceFamily::GlTF: return "gltf";
    case MaterialSourceFamily::Usd: return "usd";
    case MaterialSourceFamily::Nif: return "nif";
    case MaterialSourceFamily::Assimp: return "assimp";
    case MaterialSourceFamily::SarpProtocol: return "sarp_protocol";
    case MaterialSourceFamily::SarpStatic: return "sarp_static";
    case MaterialSourceFamily::SarpTerrain: return "sarp_terrain";
    case MaterialSourceFamily::SarpGrass: return "sarp_grass";
    default: return "unknown";
    }
}

MaterialBackendStats GetMaterialBackendStats() {
    MaterialBackendStats stats;
    for (uint32_t f = 0; f < static_cast<uint32_t>(MaterialSourceFamily::Count); ++f) {
        const materials::BackendFamilyStats family = Backends().Family(f);
        stats.families[f].slab = family.slab;
        stats.families[f].fallbackSingle = family.fallbackSingle;
    }
    return stats;
}

uint32_t SlabProgramTemplateFor(const MaterialDescription& d) {
    return SelectSlab(d).programTemplate;
}

PerMaterialSlabCB BuildSlabMaterialRow(const MaterialDescription& d) {
    return materials::MakeSlabRow(SelectSlab(d));
}

TechniqueDescriptor PickTechnique(const MaterialDescription& d) { // TODO: The alpha-test/double-sided logic is wrong here
    TechniqueDescriptor tech{};
    tech.rasterFlags = WithForwardUvSetCount(tech.rasterFlags, PickForwardUvSetCount(d));
    tech.rasterFlags = WithForwardGlint(tech.rasterFlags, d.glintEnabled);
    tech.rasterFlags = WithForwardCoat(tech.rasterFlags,
        d.openPBR.coatWeight > 0.0f ||
        HasMaterialTextureBinding(d.openPBRTextures.coatColor) ||
        HasMaterialTextureBinding(d.openPBRTextures.coatWeight) ||
        HasMaterialTextureBinding(d.openPBRTextures.coatRoughness));
    tech.rasterFlags = WithForwardFuzz(tech.rasterFlags,
        d.openPBR.fuzzWeight > 0.0f ||
        HasMaterialTextureBinding(d.openPBRTextures.fuzzColor) ||
        HasMaterialTextureBinding(d.openPBRTextures.fuzzWeight) ||
        HasMaterialTextureBinding(d.openPBRTextures.fuzzRoughness));
    const OpenPBRMaterialParameters canonicalOpenPBR = BuildCanonicalOpenPBRMaterial(d);
    tech.rasterFlags = WithForwardDiffuseRoughness(
        tech.rasterFlags,
        canonicalOpenPBR.baseDiffuseRoughness > 0.0f);
    tech.rasterFlags = WithForwardEmission(
        tech.rasterFlags,
        canonicalOpenPBR.emissionLuminance > 0.0f || HasMaterialTextureBinding(d.emissive));
    const auto transparency = PickTransparency(d);
	tech.passes.insert(Engine::Primary::ShadowMapsPass); // All materials cast shadows
    if (transparency.isTransparent && !transparency.masked) { // OIT transparency
		tech.compileFlags |= MaterialCompileFlags::MaterialCompileBlend;
		tech.compileFlags |= MaterialCompileFlags::MaterialCompileDoubleSided;
        tech.passes.insert(Engine::Primary::OITAccumulationPass);
    }
    else {
        if (transparency.isTransparent) {
			tech.compileFlags |= MaterialCompileFlags::MaterialCompileAlphaTest;
			tech.compileFlags |= MaterialCompileFlags::MaterialCompileDoubleSided;
			tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsAlphaTest;
			tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsDoubleSided;
		}
		tech.passes.insert(Engine::Primary::GBufferPass);
    }
    if (PickDescriptionDoubleSided(d)) {
		tech.compileFlags |= MaterialCompileFlags::MaterialCompileDoubleSided;
		tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsDoubleSided;
	}
	if (HasMaterialTextureBinding(d.baseColor)) {
		tech.compileFlags |= MaterialCompileFlags::MaterialCompileBaseColorTexture;
	}
	if (HasMaterialTextureBinding(d.normal)) {
		tech.compileFlags |= MaterialCompileFlags::MaterialCompileNormalMap;
	}
	if (HasMaterialTextureBinding(d.aoMap)) {
		tech.compileFlags |= MaterialCompileFlags::MaterialCompileAOTexture;
	}
    if (HasMaterialTextureBinding(d.metallic)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileMetallicTexture;
    }
    if (HasMaterialTextureBinding(d.roughness)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileRoughnessTexture;
	}
	if (HasMaterialTextureBinding(d.emissive)) {
		tech.compileFlags |= MaterialCompileFlags::MaterialCompileEmissiveTexture;
	}
    if (HasMaterialTextureBinding(d.opacity)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileOpacityTexture;
    }
	if (HasMaterialHeightBinding(d) || (d.heightMapFromBaseColorAlpha && HasMaterialTextureBinding(d.baseColor))) {
		if (d.heightMapFromBaseColorAlpha && HasMaterialTextureBinding(d.baseColor)) {
            tech.compileFlags |= MaterialCompileFlags::MaterialCompileHeightFromBaseAlpha;
        }
        if (SupportsObjectReyesGeometricDisplacement(d)) {
            tech.compileFlags |= MaterialCompileFlags::MaterialCompileGeometricDisplacement;
            tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsGeometricDisplacement;
        }
        else {
            tech.compileFlags |= MaterialCompileFlags::MaterialCompileParallax;
        }
	}
    if (UsesObjectTriplanarStochastic(d)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileObjectTriplanar;
    }
    if (SamplesMultipleUvSets(d)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileMultipleUvSets;
    }
    if (UsesObjectSpaceNormalMap(d)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileObjectSpaceNormalMap;
    }
    tech.compileFlags = WithMaterialSlabTemplate(tech.compileFlags, SlabProgramTemplateFor(d));
    if (HasMaterialTextureBinding(d.openPBRTextures.coatColor)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileOpenPBRCoatColorTexture;
    }
    if (HasMaterialTextureBinding(d.openPBRTextures.coatWeight)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileOpenPBRCoatWeightTexture;
    }
    if (HasMaterialTextureBinding(d.openPBRTextures.coatRoughness)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileOpenPBRCoatRoughnessTexture;
    }
    if (HasMaterialTextureBinding(d.openPBRTextures.fuzzColor)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileOpenPBRFuzzColorTexture;
    }
    if (HasMaterialTextureBinding(d.openPBRTextures.fuzzWeight)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileOpenPBRFuzzWeightTexture;
    }
    if (HasMaterialTextureBinding(d.openPBRTextures.fuzzRoughness)) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileOpenPBRFuzzRoughnessTexture;
    }
    if (IsMaterialTextureStreamingEnabledSetting() &&
        (HasMaterialTextureBinding(d.baseColor) ||
         HasMaterialTextureBinding(d.normal) ||
         HasMaterialTextureBinding(d.aoMap) ||
         HasMaterialTextureBinding(d.heightMap) ||
         (d.heightMapFromBaseColorAlpha && HasMaterialTextureBinding(d.baseColor)) ||
         HasMaterialTextureBinding(d.metallic) ||
         HasMaterialTextureBinding(d.roughness) ||
         HasMaterialTextureBinding(d.emissive) ||
         HasMaterialTextureBinding(d.opacity) ||
         HasMaterialTextureBinding(d.openPBRTextures.coatColor) ||
         HasMaterialTextureBinding(d.openPBRTextures.coatWeight) ||
         HasMaterialTextureBinding(d.openPBRTextures.coatRoughness) ||
         HasMaterialTextureBinding(d.openPBRTextures.fuzzColor) ||
         HasMaterialTextureBinding(d.openPBRTextures.fuzzWeight) ||
         HasMaterialTextureBinding(d.openPBRTextures.fuzzRoughness))) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileTextureStreaming;
    }
    if (d.forceVoxelMaterial) {
        tech.compileFlags |= MaterialCompileFlags::MaterialCompileVoxel;
    }

    return tech;
}

namespace {
    bool NormalTextureNeedsReconstructedZ(rhi::Format format) {
        switch (format) {
        case rhi::Format::BC5_UNorm:
        case rhi::Format::BC5_SNorm:
        case rhi::Format::R8G8_UNorm:
        case rhi::Format::R8G8_SNorm:
            return true;
        default:
            return false;
        }
    }

    bool IsDxt5Format(rhi::Format format) {
        switch (format) {
        case rhi::Format::BC3_Typeless:
        case rhi::Format::BC3_UNorm:
        case rhi::Format::BC3_UNorm_sRGB:
            return true;
        default:
            return false;
        }
    }

    const char* NormalTextureFormatName(rhi::Format format) {
        switch (format) {
        case rhi::Format::BC3_Typeless: return "BC3_Typeless/DXT5";
        case rhi::Format::BC3_UNorm: return "BC3_UNorm/DXT5";
        case rhi::Format::BC3_UNorm_sRGB: return "BC3_UNorm_sRGB/DXT5";
        case rhi::Format::BC5_UNorm: return "BC5_UNorm";
        case rhi::Format::BC5_SNorm: return "BC5_SNorm";
        case rhi::Format::R8G8_UNorm: return "R8G8_UNorm";
        case rhi::Format::R8G8_SNorm: return "R8G8_SNorm";
        default: return "other";
        }
    }

    bool HasReconstructedZChannels(const std::vector<uint32_t>& channels) {
        return channels.size() >= 3u && channels[0] == 0u && channels[1] == 1u && channels[2] == 4u;
    }

    bool RequestsRgbNormalChannels(const std::vector<uint32_t>& channels) {
        return channels.size() >= 3u && channels[0] == 0u && channels[1] == 1u && channels[2] == 2u;
    }

    uint32_t FirstChannelOrDefault(const std::vector<uint32_t>& channels, uint32_t fallback) {
        return channels.empty() ? fallback : channels[0];
    }

    bool ReadHeightAtlasStreamingEnabled() {
        char* value = nullptr;
        size_t valueSize = 0;
        if (_dupenv_s(&value, &valueSize, "SARP_HEIGHT_ATLAS_STREAMING") != 0 || value == nullptr || *value == '\0') {
            if (value) {
                std::free(value);
            }
            return true;
        }
        std::string text(value);
        std::free(value);
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return text != "0" && text != "false" && text != "no" && text != "off";
    }

    bool HeightAtlasStreamingEnabledForMaterialUpload() {
        static const bool enabled = ReadHeightAtlasStreamingEnabled();
        return enabled;
    }

    DirectX::XMUINT3 RgbChannelsOrDefault(const std::vector<uint32_t>& channels) {
        return DirectX::XMUINT3{
            channels.size() > 0u ? channels[0] : 0u,
            channels.size() > 1u ? channels[1] : 1u,
            channels.size() > 2u ? channels[2] : 2u
        };
    }

    DirectX::XMUINT4 RgbaChannelsOrDefault(const std::vector<uint32_t>& channels) {
        return DirectX::XMUINT4{
            channels.size() > 0u ? channels[0] : 0u,
            channels.size() > 1u ? channels[1] : 1u,
            channels.size() > 2u ? channels[2] : 2u,
            channels.size() > 3u ? channels[3] : 3u
        };
    }
}

Material::Material(const std::string& name,
    MaterialFlags materialFlags, PSOFlags psoFlags)
    : m_name(name), m_psoFlags(psoFlags) {
    auto& resourceManager = ::ResourceManager::GetInstance();
    m_materialData.materialFlags = materialFlags;
}

Material::Material(const std::string& name,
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
    bool brniflyModelSpaceNormals)
    : m_name(name),
    m_psoFlags(psoFlags),
    m_baseColorTexture(baseColorTexture),
    m_normalTexture(normalTexture),
    m_aoMap(aoMap),
    m_heightMap(heightMap),
    m_metallicTexture(metallicTexture),
    m_roughnessTexture(roughnessTexture),
    m_emissiveTexture(emissiveTexture),
	m_opacityTexture(opacityTexture),
    m_baseColorUvSetIndex(baseColorUvSetIndex),
    m_normalUvSetIndex(normalUvSetIndex),
    m_aoUvSetIndex(aoUvSetIndex),
    m_heightUvSetIndex(heightUvSetIndex),
    m_metallicUvSetIndex(metallicUvSetIndex),
    m_roughnessUvSetIndex(roughnessUvSetIndex),
    m_emissiveUvSetIndex(emissiveUvSetIndex),
    m_opacityUvSetIndex(opacityUvSetIndex),
    m_metallicFactor(metallicFactor),
    m_roughnessFactor(roughnessFactor),
    m_baseColorFactor(baseColorFactor),
    m_emissiveFactor(emissiveFactor),
	m_technique(technique),
    m_openPBRMaterial(openPBRMaterial),
    m_openPBRTextures(openPBRTextures),
    m_brniflyVertexAlpha(brniflyVertexAlpha),
    m_brniflyZBufferWrite(brniflyZBufferWrite),
    m_brniflyDecal(brniflyDecal),
    m_brniflyDynamicDecal(brniflyDynamicDecal),
    m_brniflyModelSpaceNormals(brniflyModelSpaceNormals)
{
    m_materialData.materialFlags = materialFlags;
    m_materialData.ambientStrength = 0.5f;
    m_materialData.specularStrength = 2.0f;
    m_materialData.heightMapScale = heightMapScale;
    m_materialData.textureScale = 1.0f;
    m_materialData.geometricDisplacementMin = geometricDisplacementMin;
    m_materialData.geometricDisplacementMax = geometricDisplacementMax;
    m_materialData.geometricDisplacementEnabled = geometricDisplacementEnabled ? 1u : 0u;
    m_materialData.baseColorFactor = baseColorFactor;
    m_materialData.emissiveFactor = emissiveFactor;
    m_materialData.metallicFactor = metallicFactor;
    m_materialData.roughnessFactor = roughnessFactor;
    m_materialData.alphaCutoff = alphaCutoff;
	m_baseColorChannels = baseColorChannels;
	m_normalChannels = normalChannels;
	m_aoChannel = aoChannel;
	m_heightChannel = heightChannel;
	m_metallicChannel = metallicChannel;
	m_roughnessChannel = roughnessChannel;
	m_emissiveChannels = emissiveChannels;
    m_materialData.baseColorUvSetIndex = m_baseColorUvSetIndex;
    m_materialData.normalUvSetIndex = m_normalUvSetIndex;
    m_materialData.aoUvSetIndex = m_aoUvSetIndex;
    m_materialData.heightUvSetIndex = m_heightUvSetIndex;
    m_materialData.metallicUvSetIndex = m_metallicUvSetIndex;
    m_materialData.roughnessUvSetIndex = m_roughnessUvSetIndex;
    m_materialData.emissiveUvSetIndex = m_emissiveUvSetIndex;
    m_materialData.opacityUvSetIndex = m_opacityUvSetIndex;

    // Which baked opacity micromaps this material's alpha test can use: the preprocessor computes the same identity from
    // the same material (SARP's OpacityMicromapBake), so a mesh drawn with another texture or cutoff finds none.
    if ((materialFlags & MATERIAL_ALPHA_TEST) != 0u) {
        CLodCache::OpacityMicromapMaterialKey key{};
        if ((materialFlags & MATERIAL_BASE_COLOR_TEXTURE) != 0u && m_baseColorTexture && m_baseColorTexture->IsPipelineTexture()) {
            key.baseColorTexture = m_baseColorTexture->PipelineCacheKey();
        }
        if ((materialFlags & MATERIAL_OPACITY_TEXTURE) != 0u && m_opacityTexture && m_opacityTexture->IsPipelineTexture()) {
            key.opacityTexture = m_opacityTexture->PipelineCacheKey();
        }
        key.baseColorUvSet = m_baseColorUvSetIndex;
        key.opacityUvSet = m_opacityUvSetIndex;
        key.alphaCutoff = alphaCutoff;
        key.alphaFactor = baseColorFactor.w;
        m_materialData.ommIdentity = CLodCache::OpacityMicromapIdentity(key);
    }
}

Material::~Material() {
    if (m_backendCategory == kNotRecorded) return;
    Backends().Remove(FamilyIndex(m_sourceFamily), static_cast<materials::ProgramCategory>(m_backendCategory));
}

void Material::RecordBackend(const MaterialDescription& desc) {
    if (m_backendCategory != kNotRecorded) return;
    const materials::ProgramSelection selection = SelectSlab(desc);
    m_slabRow = materials::MakeSlabRow(selection);
    m_programSource = std::make_shared<const MaterialDescription>(desc);
    m_sourceFamily = desc.sourceFamily;
    m_backendCategory = static_cast<uint32_t>(selection.category);
    Backends().Add(FamilyIndex(m_sourceFamily), static_cast<materials::ProgramCategory>(m_backendCategory));
}

void Material::SetUvTransform(const MaterialUvTransform& transform)
{
    m_uvTransform = transform;
    BuildMaterialUvTransformGpu(transform, m_materialData.uvTransformLinearDelta, m_materialData.uvTransformOffset);
    if (!transform.IsIdentity()) {
        m_materialData.ommIdentity = 0u;
    }
}

void Material::SetBaseColor(DirectX::XMFLOAT3 color)
{
    m_baseColorFactor = { color.x, color.y, color.z, m_baseColorFactor.w };
    m_materialData.baseColorFactor = { color.x, color.y, color.z, m_materialData.baseColorFactor.w };
    m_openPBRMaterial.baseColor = color;
    if (m_programSource) {
        auto edited = std::make_shared<MaterialDescription>(*m_programSource);
        if (edited->materialModel == MaterialModel::OpenPBR) {
            edited->openPBR.baseColor = color;
        } else {
            edited->diffuseColor = { color.x, color.y, color.z, edited->diffuseColor.w };
            edited->baseColor.factor = 1.0f;
        }
        m_programSource = std::move(edited);
    }
}

void Material::SetLogicalTextureSourcePaths(const MaterialDescription& desc)
{
    m_baseColorSourcePath = desc.baseColor.sourcePath;
    m_normalSourcePath = desc.normal.sourcePath;
    m_aoSourcePath = desc.aoMap.sourcePath;
    m_heightSourcePath = desc.heightMapFromBaseColorAlpha ? desc.baseColor.sourcePath : desc.heightMap.sourcePath;
    m_roughnessSourcePath = desc.roughness.sourcePath;
    m_metallicSourcePath = desc.metallic.sourcePath;
    m_emissiveSourcePath = desc.emissive.sourcePath;
    m_opacitySourcePath = desc.opacity.sourcePath;
}

void Material::ForEachReferencedTexture(const std::function<void(const std::shared_ptr<TextureAsset>&)>& visitor) const {
    auto visitTexture = [&](const std::shared_ptr<TextureAsset>& texture) {
        if (texture) {
            visitor(texture);
        }
    };

    visitTexture(m_baseColorTexture);
    visitTexture(m_normalTexture);
    visitTexture(m_aoMap);
    visitTexture(m_heightMap);
    visitTexture(m_metallicTexture);
    visitTexture(m_roughnessTexture);
    visitTexture(m_emissiveTexture);
    visitTexture(m_opacityTexture);

    visitTexture(m_openPBRTextures.coatColor.texture);
    visitTexture(m_openPBRTextures.coatWeight.texture);
    visitTexture(m_openPBRTextures.coatRoughness.texture);
    visitTexture(m_openPBRTextures.fuzzColor.texture);
    visitTexture(m_openPBRTextures.fuzzWeight.texture);
    visitTexture(m_openPBRTextures.fuzzRoughness.texture);
    for (const auto& additional : m_additionalTextures) visitTexture(additional.binding.texture);
}

MaterialDescription Material::ToCacheDescription() const
{
    auto sourcePathFor = [](const std::string& logicalPath, const std::shared_ptr<TextureAsset>& texture) {
        if (!logicalPath.empty()) {
            return logicalPath;
        }
        return texture ? texture->Meta().filePath : std::string{};
    };

    MaterialDescription desc{};
    desc.sourceMaterialIdentity =
        static_cast<std::uint64_t>(m_materialData.sourceMaterialId.x) |
        (static_cast<std::uint64_t>(m_materialData.sourceMaterialId.y) << 32u);
    desc.semanticFamily = m_materialData.semanticFamily;
    desc.surfaceFlags = m_materialData.surfaceFlags;
    desc.diagnosticReason = m_diagnosticReason;
    desc.name = m_name;
    desc.diffuseColor = m_baseColorFactor;
    desc.emissiveColor = m_emissiveFactor;
    desc.alphaCutoff = m_materialData.alphaCutoff;
    desc.heightMapScale = m_materialData.heightMapScale;
    desc.geometricDisplacementMin = m_materialData.geometricDisplacementMin;
    desc.geometricDisplacementMax = m_materialData.geometricDisplacementMax;
    desc.enableGeometricDisplacement =
        (m_materialData.materialFlags & MaterialFlags::MATERIAL_GEOMETRIC_DISPLACEMENT) != 0u;
    desc.geometricDisplacementOptIn = m_geometricDisplacementOptIn;
    desc.forceDoubleSided = (m_materialData.materialFlags & MaterialFlags::MATERIAL_DOUBLE_SIDED) != 0u;
    desc.negateNormals = (m_materialData.materialFlags & MaterialFlags::MATERIAL_NEGATE_NORMALS) != 0u;
    desc.invertNormalGreen = (m_materialData.materialFlags & MaterialFlags::MATERIAL_INVERT_NORMAL_GREEN) != 0u;
    if ((m_materialData.materialFlags & MaterialFlags::MATERIAL_OPACITY_TEXTURE) != 0u) {
        desc.blendState = BlendState::BLEND_STATE_BLEND;
    } else if ((m_materialData.materialFlags & MaterialFlags::MATERIAL_ALPHA_TEST) != 0u) {
        desc.blendState = BlendState::BLEND_STATE_MASK;
    }

    desc.baseColor = TextureAndConstant{ m_baseColorTexture, 1.0f, m_baseColorChannels };
    desc.baseColor.uvSetIndex = m_baseColorUvSetIndex;
    desc.baseColor.sourcePath = sourcePathFor(m_baseColorSourcePath, m_baseColorTexture);
    desc.normal = TextureAndConstant{ m_normalTexture, 1.0f, m_normalChannels };
    desc.normal.uvSetIndex = m_normalUvSetIndex;
    desc.normal.sourcePath = sourcePathFor(m_normalSourcePath, m_normalTexture);
    desc.aoMap = TextureAndConstant{ m_aoMap, 1.0f, m_aoChannel };
    desc.aoMap.uvSetIndex = m_aoUvSetIndex;
    desc.aoMap.sourcePath = sourcePathFor(m_aoSourcePath, m_aoMap);
    desc.heightMapFromBaseColorAlpha = (m_materialData.materialFlags & MaterialFlags::MATERIAL_HEIGHT_FROM_BASE_ALPHA) != 0u;
    if (desc.heightMapFromBaseColorAlpha) {
        desc.heightMap = {};
        desc.heightMap.channels = { 3u };
        desc.heightMap.uvSetIndex = m_baseColorUvSetIndex;
        desc.heightMap.sourcePath = {};
    } else {
        desc.heightMap = TextureAndConstant{ m_heightMap, 1.0f, m_heightChannel };
        desc.heightMap.uvSetIndex = m_heightUvSetIndex;
        desc.heightMap.sourcePath = sourcePathFor(m_heightSourcePath, m_heightMap);
        if (static_cast<ObjectSurfaceSamplingMode>(m_materialData.objectSurfaceSamplingMode) == ObjectSurfaceSamplingMode::AtlasBakedHeight) {
            desc.heightMap.uvSetName = "__object_reyes_atlas_height";
        }
    }
    desc.metallic = TextureAndConstant{ m_metallicTexture, m_metallicFactor, m_metallicChannel };
    desc.metallic.uvSetIndex = m_metallicUvSetIndex;
    desc.metallic.sourcePath = sourcePathFor(m_metallicSourcePath, m_metallicTexture);
    desc.roughness = TextureAndConstant{ m_roughnessTexture, m_roughnessFactor, m_roughnessChannel };
    desc.roughness.uvSetIndex = m_roughnessUvSetIndex;
    desc.roughness.sourcePath = sourcePathFor(m_roughnessSourcePath, m_roughnessTexture);
    desc.emissive = TextureAndConstant{ m_emissiveTexture, 1.0f, m_emissiveChannels };
    desc.emissive.uvSetIndex = m_emissiveUvSetIndex;
    desc.emissive.sourcePath = sourcePathFor(m_emissiveSourcePath, m_emissiveTexture);
    // The alpha is diffuseColor.w (m_baseColorFactor.w, set from an opacity factor by Material.h): not again here (BF-4).
    desc.opacity = TextureAndConstant{ m_opacityTexture, 1.0f };
    desc.opacity.uvSetIndex = m_opacityUvSetIndex;
    desc.opacity.sourcePath = sourcePathFor(m_opacitySourcePath, m_opacityTexture);
    desc.openPBR = m_openPBRMaterial;
    desc.openPBRTextures = m_openPBRTextures;
    desc.additionalTextures = m_additionalTextures;
    desc.glintEnabled = m_materialData.glintEnabled != 0u;
    desc.glint = UnpackMaterialGlint(m_materialData.glintParameters);
    desc.objectSurfaceSamplingMode = static_cast<ObjectSurfaceSamplingMode>(m_materialData.objectSurfaceSamplingMode);
    desc.objectSurfaceUseTriplanarProjection =
        (m_materialData.materialFlags & MaterialFlags::MATERIAL_OBJECT_TRIPLANAR_STOCHASTIC) != 0u;
    desc.objectSurfaceUseTripleTapStochastic = desc.objectSurfaceUseTriplanarProjection;
    desc.objectSurfaceTexelDensity = m_materialData.objectSurfaceTexelDensity;
    desc.staticTextureOverrideSourceName = m_staticTextureOverrideSourceName;
    desc.uvTransform = m_uvTransform;
    desc.extensionKind = m_extensionKind;
    desc.brniflyVertexAlpha = m_brniflyVertexAlpha;
    desc.brniflyZBufferWrite = m_brniflyZBufferWrite;
    desc.brniflyDecal = m_brniflyDecal;
    desc.brniflyDynamicDecal = m_brniflyDynamicDecal;
    desc.brniflyModelSpaceNormals = m_brniflyModelSpaceNormals;
    desc.materialModel = m_materialModel;
    desc.sourceFamily = m_sourceFamily;
    return desc;
}

void Material::SetHeightmap(std::shared_ptr<TextureAsset> heightmap) {
    m_materialData.materialFlags |= MaterialFlags::MATERIAL_PARALLAX;
    m_heightMap = heightmap;
    auto image = heightmap ? heightmap->ImagePtr() : nullptr;
    if (!image) {
        return;
    }
    if (!heightmap->IsUsingFallbackImage() && heightmap->HasUsableImage()) {
        image->SetName("HeightMap");
        org::memory::SetResourceUsageHint(*image, "Material textures");
    }
    m_materialData.heightMapIndex = image->GetSRVInfo(0).slot.index;
    m_materialData.heightSamplerIndex = 0u;
}

void Material::SetTextureScale(float scale) {
    m_materialData.textureScale = scale;
}

void Material::SetHeightmapScale(float scale) {
    m_materialData.heightMapScale = scale;
}

void Material::SetCompileFlagsID(uint32_t id) {
    m_materialData.compileFlagsID = id;
}

void Material::SetOpenPBRMaterialDataIndex(uint32_t index) {
    m_materialData.openPBRMaterialDataIndex = index;
}

void Material::MergeReyesUvDensity(DirectX::XMFLOAT2 density) {
    if (std::isfinite(density.x) && density.x > 0.0f) {
        m_materialData.reyesUvDensity.x = std::max(m_materialData.reyesUvDensity.x, density.x);
    }
    if (std::isfinite(density.y) && density.y > 0.0f) {
        m_materialData.reyesUvDensity.y = std::max(m_materialData.reyesUvDensity.y, density.y);
    }
}

void Material::SetTerrainSetIndex(uint32_t index, bool terrainParallaxCapable) {
    m_materialData.materialFlags |= MaterialFlags::MATERIAL_TERRAIN;
    m_technique.compileFlags |= MaterialCompileFlags::MaterialCompileTerrain;
    m_materialData.terrainSetIndex = index;
    m_materialData.reyesUvDensity.x = std::max(m_materialData.reyesUvDensity.x, 1.0f);
    m_materialData.reyesUvDensity.y = std::max(m_materialData.reyesUvDensity.y, 1.0f);
    if (m_materialData.geometricDisplacementEnabled != 0u) {
        m_materialData.materialFlags &= ~MaterialFlags::MATERIAL_PARALLAX;
        m_materialData.materialFlags |= MaterialFlags::MATERIAL_GEOMETRIC_DISPLACEMENT;
        m_technique.compileFlags |= MaterialCompileFlags::MaterialCompileGeometricDisplacement;
        m_technique.compileFlags = static_cast<MaterialCompileFlags>(
            static_cast<uint64_t>(m_technique.compileFlags) &
            ~static_cast<uint64_t>(MaterialCompileFlags::MaterialCompileParallax));
        m_technique.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsGeometricDisplacement;
    }
    else if (terrainParallaxCapable) {
        m_materialData.materialFlags |= MaterialFlags::MATERIAL_PARALLAX | MaterialFlags::MATERIAL_TEXTURED;
        m_materialData.materialFlags &= ~MaterialFlags::MATERIAL_GEOMETRIC_DISPLACEMENT;
        m_technique.compileFlags |= MaterialCompileFlags::MaterialCompileParallax;
        m_technique.compileFlags = static_cast<MaterialCompileFlags>(
            static_cast<uint64_t>(m_technique.compileFlags) &
            ~static_cast<uint64_t>(MaterialCompileFlags::MaterialCompileGeometricDisplacement));
        m_technique.rasterFlags = static_cast<MaterialRasterFlags>(
            static_cast<uint32_t>(m_technique.rasterFlags) &
            ~static_cast<uint32_t>(MaterialRasterFlags::MaterialRasterFlagsGeometricDisplacement));
    }
}

void Material::SetRasterBucketIndex(uint32_t index) {
	m_materialData.rasterBuckedIndex = index;
}

std::shared_ptr<Material> Material::GetDefaultMaterial() {
    if (defaultMaterial) {
        return defaultMaterial;
    }

    MaterialDescription desc = {};
	desc.name = "DefaultMaterial";
	desc.alphaCutoff = 0.5f;
	desc.diffuseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
	desc.emissiveColor = { 0.0f, 0.0f, 0.0f, 1.0f };
	desc.baseColor = { nullptr, 1.0f, { 0, 1, 2, 3 } };
	desc.metallic = { nullptr, 0.0f, { 0 } };
	desc.roughness = { nullptr, 0.5f, { 0 } };
	desc.emissive = { nullptr, 1.0f, { 0, 1, 2 } };
	desc.opacity = { nullptr, 1.0f, { 0 } };
	desc.aoMap = { nullptr, 1.0f, { 0 } };
	desc.heightMap = { nullptr, 1.0f, { 0 } };
	desc.normal = { nullptr, 1.0f, { 0, 1, 2 } };

    defaultMaterial = Material::CreateShared(desc);

    return defaultMaterial;
}

void Material::RefreshTextureBindings(
    org::runtime::IDescriptorService* descriptorService, const MaterialTextureFallbacks& fallbacks) {
    // A texture without a published image binds a neutral fallback. Descriptor 0 belongs to an unrelated resource.
    const auto fallbackIndex = [&](uint32_t index) {
        if (index == MaterialTextureFallbacks::kUnset) {
            throw std::logic_error("Material '" + m_name + "' has a texture without an image, and no fallback textures exist");
        }
        return index;
    };
    const bool textureStreamingEnabled = IsMaterialTextureStreamingEnabledSetting();
	// Rebuild the complete descriptor tuple from the current TextureAssets.  Leaving
	// one field untouched when an asset is removed or temporarily has no published
	// image retains a descriptor that may already have entered deferred retirement.
	m_materialData.baseColorTextureIndex = 0u;
	m_materialData.baseColorSamplerIndex = 0u;
	m_materialData.normalTextureIndex = 0u;
	m_materialData.normalSamplerIndex = 0u;
	m_materialData.metallicTextureIndex = 0u;
	m_materialData.metallicSamplerIndex = 0u;
	m_materialData.roughnessTextureIndex = 0u;
	m_materialData.roughnessSamplerIndex = 0u;
	m_materialData.emissiveTextureIndex = 0u;
	m_materialData.emissiveSamplerIndex = 0u;
	m_materialData.aoMapIndex = 0u;
	m_materialData.aoSamplerIndex = 0u;
	m_materialData.heightMapIndex = 0u;
	m_materialData.heightSamplerIndex = 0u;
	m_materialData.opacityTextureIndex = 0u;
	m_materialData.opacitySamplerIndex = 0u;
    m_materialData.baseColorStreamingTextureID = 0u;
    m_materialData.normalStreamingTextureID = 0u;
    m_materialData.metallicStreamingTextureID = 0u;
    m_materialData.roughnessStreamingTextureID = 0u;
    m_materialData.emissiveStreamingTextureID = 0u;
    m_materialData.aoStreamingTextureID = 0u;
    m_materialData.heightStreamingTextureID = 0u;
    m_materialData.opacityStreamingTextureID = 0u;

    auto annotateMaterialTexture = [](const std::shared_ptr<TextureAsset>& texture, const char* name) {
        if (!texture || texture->IsUsingFallbackImage() || !texture->HasUsableImage()) {
            return;
        }

        auto image = texture->ImagePtr();
        if (!image) {
            return;
        }

        org::memory::SetResourceUsageHint(*image, "Material textures");
        image->SetName(name);
    };

    if (m_baseColorTexture != nullptr) {
        m_materialData.baseColorSamplerIndex = descriptorService ? m_baseColorTexture->SamplerDescriptorIndex(*descriptorService) : 0u;
        m_materialData.baseColorStreamingTextureID = textureStreamingEnabled ? m_baseColorTexture->GetStreamingTextureID() : 0u;
        m_materialData.baseColorChannels = RgbaChannelsOrDefault(m_baseColorChannels);
        m_materialData.baseColorUvSetIndex = m_baseColorUvSetIndex;
        auto image = m_baseColorTexture->ImagePtr();
        m_materialData.baseColorTextureIndex = image ? image->GetSRVInfo(0).slot.index : fallbackIndex(fallbacks.white);
        if (image) {
            annotateMaterialTexture(m_baseColorTexture, "BaseColorTexture");
        }
    }
    if (m_normalTexture != nullptr) {
        m_materialData.normalSamplerIndex = descriptorService ? m_normalTexture->SamplerDescriptorIndex(*descriptorService) : 0u;
        m_materialData.normalStreamingTextureID = textureStreamingEnabled ? m_normalTexture->GetStreamingTextureID() : 0u;
        m_materialData.normalChannels = RgbChannelsOrDefault(m_normalChannels);
        m_materialData.normalUvSetIndex = m_normalUvSetIndex;
        const auto normalFormat = m_normalTexture->Format();
        if (NormalTextureNeedsReconstructedZ(normalFormat)) {
            if (!HasReconstructedZChannels(m_normalChannels)) {
                spdlog::warn(
                    "Material '{}' normal texture '{}' uses {} but requested channels ({},{},{}); forcing reconstructed-Z channels (0,1,4).",
                    m_name,
                    !m_normalSourcePath.empty() ? m_normalSourcePath : m_normalTexture->Meta().filePath,
                    NormalTextureFormatName(normalFormat),
                    m_normalChannels.size() > 0u ? m_normalChannels[0] : 0u,
                    m_normalChannels.size() > 1u ? m_normalChannels[1] : 0u,
                    m_normalChannels.size() > 2u ? m_normalChannels[2] : 0u);
            }
            m_normalChannels = { 0u, 1u, 4u };
            m_materialData.normalChannels = RgbChannelsOrDefault(m_normalChannels);
            // The program path reads the description: give it the same two-channel decode, or it samples the absent z.
            if (m_programSource && m_programSource->normal.channels != m_normalChannels) {
                auto edited = std::make_shared<MaterialDescription>(*m_programSource);
                edited->normal.channels = m_normalChannels;
                m_programSource = std::move(edited);
            }
        }
        else if (IsDxt5Format(normalFormat) && RequestsRgbNormalChannels(m_normalChannels)) {
            spdlog::warn(
                "Material '{}' normal texture '{}' uses {} but requested RGB channels (0,1,2); DXT5 normal maps usually need an explicit packed-channel convention.",
                m_name,
                !m_normalSourcePath.empty() ? m_normalSourcePath : m_normalTexture->Meta().filePath,
                NormalTextureFormatName(normalFormat));
        }
        auto image = m_normalTexture->ImagePtr();
        m_materialData.normalTextureIndex = image ? image->GetSRVInfo(0).slot.index : fallbackIndex(fallbacks.flatNormal);
        if (image) {
            annotateMaterialTexture(m_normalTexture, "NormalTexture");
        }
    }
    if (m_aoMap != nullptr) {
        m_materialData.aoSamplerIndex = descriptorService ? m_aoMap->SamplerDescriptorIndex(*descriptorService) : 0u;
        m_materialData.aoStreamingTextureID = textureStreamingEnabled ? m_aoMap->GetStreamingTextureID() : 0u;
        m_materialData.aoChannel = FirstChannelOrDefault(m_aoChannel, 0u);
        m_materialData.aoUvSetIndex = m_aoUvSetIndex;
        auto image = m_aoMap->ImagePtr();
        m_materialData.aoMapIndex = image ? image->GetSRVInfo(0).slot.index : fallbackIndex(fallbacks.white);
        if (image) {
            annotateMaterialTexture(m_aoMap, "AOMap");
        }
    }
    if (m_heightMap != nullptr) {
        m_materialData.heightSamplerIndex = descriptorService ? m_heightMap->SamplerDescriptorIndex(*descriptorService) : 0u;
        m_materialData.heightStreamingTextureID = textureStreamingEnabled ? m_heightMap->GetStreamingTextureID() : 0u;
        m_materialData.heightChannel = FirstChannelOrDefault(m_heightChannel, 0u);
        m_materialData.heightUvSetIndex = m_heightUvSetIndex;
        auto image = m_heightMap->ImagePtr();
        m_materialData.heightMapIndex = image ? image->GetSRVInfo(0).slot.index : fallbackIndex(fallbacks.white);
        if (image) {
            annotateMaterialTexture(m_heightMap, "HeightMap");
        }
    }
    if (m_metallicTexture != nullptr) {
        m_materialData.metallicSamplerIndex = descriptorService ? m_metallicTexture->SamplerDescriptorIndex(*descriptorService) : 0u;
        m_materialData.metallicStreamingTextureID = textureStreamingEnabled ? m_metallicTexture->GetStreamingTextureID() : 0u;
        m_materialData.metallicChannel = FirstChannelOrDefault(m_metallicChannel, 0u);
        m_materialData.metallicUvSetIndex = m_metallicUvSetIndex;
        auto image = m_metallicTexture->ImagePtr();
        m_materialData.metallicTextureIndex = image ? image->GetSRVInfo(0).slot.index : fallbackIndex(fallbacks.white);
        if (image) {
            annotateMaterialTexture(m_metallicTexture, "MetallicTexture");
        }
    }
    if (m_roughnessTexture != nullptr) {
        m_materialData.roughnessSamplerIndex = descriptorService ? m_roughnessTexture->SamplerDescriptorIndex(*descriptorService) : 0u;
        m_materialData.roughnessStreamingTextureID = textureStreamingEnabled ? m_roughnessTexture->GetStreamingTextureID() : 0u;
        m_materialData.roughnessChannel = FirstChannelOrDefault(m_roughnessChannel, 0u);
        m_materialData.roughnessUvSetIndex = m_roughnessUvSetIndex;
        auto image = m_roughnessTexture->ImagePtr();
        m_materialData.roughnessTextureIndex = image ? image->GetSRVInfo(0).slot.index : fallbackIndex(fallbacks.white);
        if (image) {
            annotateMaterialTexture(m_roughnessTexture, "RoughnessTexture");
        }
    }
    if (m_metallicTexture == m_roughnessTexture && m_metallicTexture != nullptr && !m_roughnessTexture->IsUsingFallbackImage() && m_roughnessTexture->HasUsableImage()) {
        if (auto image = m_roughnessTexture->ImagePtr()) {
            image->SetName("MetallicRoughnessTexture");
        }
    }

    if (m_emissiveTexture != nullptr) {
        m_materialData.emissiveSamplerIndex = descriptorService ? m_emissiveTexture->SamplerDescriptorIndex(*descriptorService) : 0u;
        m_materialData.emissiveStreamingTextureID = textureStreamingEnabled ? m_emissiveTexture->GetStreamingTextureID() : 0u;
        m_materialData.emissiveChannels = RgbChannelsOrDefault(m_emissiveChannels);
        m_materialData.emissiveUvSetIndex = m_emissiveUvSetIndex;
        auto image = m_emissiveTexture->ImagePtr();
        m_materialData.emissiveTextureIndex = image ? image->GetSRVInfo(0).slot.index : fallbackIndex(fallbacks.white);
        if (image) {
            annotateMaterialTexture(m_emissiveTexture, "EmissiveTexture");
        }
    }

    if (m_opacityTexture != nullptr) {
        m_materialData.opacitySamplerIndex = descriptorService ? m_opacityTexture->SamplerDescriptorIndex(*descriptorService) : 0u;
        m_materialData.opacityStreamingTextureID = textureStreamingEnabled ? m_opacityTexture->GetStreamingTextureID() : 0u;
        m_materialData.opacityUvSetIndex = m_opacityUvSetIndex;
        auto image = m_opacityTexture->ImagePtr();
        m_materialData.opacityTextureIndex = image ? image->GetSRVInfo(0).slot.index : fallbackIndex(fallbacks.white);
        if (image) {
            annotateMaterialTexture(m_opacityTexture, "OpacityTexture");
        }
    }

    auto nameOpenPBRTexture = [](std::shared_ptr<TextureAsset> const& texture, const char* name) {
        if (texture != nullptr && !texture->IsUsingFallbackImage() && texture->HasUsableImage()) {
            auto image = texture->ImagePtr();
            if (!image) {
                return;
            }
            org::memory::SetResourceUsageHint(*image, "Material textures");
            image->SetName(name);
        }
    };

    nameOpenPBRTexture(m_openPBRTextures.coatColor.texture, "OpenPBRCoatColorTexture");
    nameOpenPBRTexture(m_openPBRTextures.coatWeight.texture, "OpenPBRCoatWeightTexture");
    nameOpenPBRTexture(m_openPBRTextures.coatRoughness.texture, "OpenPBRCoatRoughnessTexture");
    nameOpenPBRTexture(m_openPBRTextures.fuzzColor.texture, "OpenPBRFuzzColorTexture");
    nameOpenPBRTexture(m_openPBRTextures.fuzzWeight.texture, "OpenPBRFuzzWeightTexture");
    nameOpenPBRTexture(m_openPBRTextures.fuzzRoughness.texture, "OpenPBRFuzzRoughnessTexture");

}
