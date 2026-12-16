#include <stdexcept>
#include "BasicRenderer/Assets/Material.h"
#include "Assets/Textures/TextureFactory.h"
#include "Runtime/Resources/ResourceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include <CLod/Runtime/CLodCommon.h>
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
#include <BasicRenderer/Assets/MaterialCoverage.h>
#include "Resources/PixelBuffer.h"
#include "Render/MemoryIntrospectionAPI.h"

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

TechniqueDescriptor PickTechnique(const MaterialDescription& d) { // TODO: The alpha-test/double-sided logic is wrong here
    TechniqueDescriptor tech{};
    const auto transparency = PickTransparency(d);
	tech.passes.insert(Engine::Primary::ShadowMapsPass); // All materials cast shadows
    if (transparency.isTransparent && !transparency.masked) { // OIT transparency
		tech.alphaBlend = true;
        tech.passes.insert(Engine::Primary::OITAccumulationPass);
    }
    else {
        if (transparency.isTransparent) {
			tech.alphaTest = true;
			tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsAlphaTest;
			tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsDoubleSided;
		}
		tech.passes.insert(Engine::Primary::GBufferPass);
    }
    if (PickDescriptionDoubleSided(d)) {
		tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsDoubleSided;
	}
	if (HasMaterialHeightBinding(d) || (d.heightMapFromBaseColorAlpha && HasMaterialTextureBinding(d.baseColor))) {
        if (SupportsObjectReyesGeometricDisplacement(d)) {
            tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsGeometricDisplacement;
        }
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

    // Which baked opacity micromaps the description's coverage row can use (the row a material keeps while it has no content
    // program): its coverage's identity, as the preprocessor computes it (ContentMaterialCoverage).
    m_materialData.ommIdentity = br::render::MaterialCoverageOmmIdentity(br::render::DescriptionMaterialCoverage(*this));
}

Material::~Material() = default;

void Material::RecordProgramSource(const MaterialDescription& desc) {
    if (m_programSource) return;
    m_programSource = std::make_shared<const MaterialDescription>(desc);
    m_sourceFamily = desc.sourceFamily;
}

namespace {
    // The row description of a graph-sourced glTF material (W121): the fixed slots, factors and flags the row, the ray tracing
    // alpha test and the opacity micromap bake read, mapped as the glTF importer mapped them before OP9.5.
    MaterialDescription GltfRowDescription(const MaterialGraphSource& source) {
        const slab::mg::library::GltfMaterialArguments& g = source.gltf;
        const auto asset = [&](const slab::mg::library::TextureSlot& slot) -> std::shared_ptr<TextureAsset> {
            if (!slot.Present()) return nullptr;
            const auto found = source.textures.find(slot.file);
            return found != source.textures.end() ? found->second : nullptr;
        };
        const auto bind = [&](TextureAndConstant& binding, const slab::mg::library::TextureSlot& slot, size_t channelCount) {
            binding.texture = asset(slot);
            binding.uvSetIndex = slot.uvSet;
            binding.channels.assign(slot.channels.begin(), slot.channels.begin() + channelCount);
        };
        const auto f3 = [](const std::array<double, 3>& v) {
            return DirectX::XMFLOAT3{ static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]) };
        };

        MaterialDescription desc;
        desc.name = g.name;
        desc.baseColor = { nullptr, 1.0f, { 0, 1, 2, 3 } };
        desc.metallic = { nullptr, static_cast<float>(g.metallicFactor), { 2 } };
        desc.roughness = { nullptr, static_cast<float>(g.roughnessFactor), { 1 } };
        desc.emissive = { nullptr, 1.0f, { 0, 1, 2 } };
        desc.opacity = { nullptr, 1.0f, { 3 } };
        desc.aoMap = { nullptr, 1.0f, { 0 } };
        desc.heightMap = { nullptr, 1.0f, { 0 } };
        desc.normal = { nullptr, 1.0f, { 0, 1, 2 } };
        desc.invertNormalGreen = false;
        desc.diffuseColor = { static_cast<float>(g.baseColorFactor[0]), static_cast<float>(g.baseColorFactor[1]),
            static_cast<float>(g.baseColorFactor[2]), static_cast<float>(g.baseColorFactor[3]) };
        if (g.baseColorTexture.Present()) bind(desc.baseColor, g.baseColorTexture, 4);
        if (g.metallicTexture.Present()) bind(desc.metallic, g.metallicTexture, 1);
        if (g.roughnessTexture.Present()) bind(desc.roughness, g.roughnessTexture, 1);
        if (g.normal.texture.Present()) {
            bind(desc.normal, g.normal.texture, 3);
            if (g.normal.reconstructZ) desc.normal.channels[2] = 4u;
            desc.normal.factor = static_cast<float>(g.normal.scale);
            // The graph's frame reads an OpenGL map as stored; the row's fixed decode flips green for one
            // (MaterialDescriptionGraph's converter: invertGreen = !invertNormalGreen for a tangent-space map).
            desc.invertNormalGreen = !g.normal.invertGreen;
        }
        if (g.occlusionTexture.Present()) {
            bind(desc.aoMap, g.occlusionTexture, 1);
            desc.aoMap.factor = static_cast<float>(g.occlusionStrength);
        }
        const float strength = static_cast<float>(g.emissiveStrength);
        desc.emissiveColor = { static_cast<float>(g.emissiveFactor[0]) * strength, static_cast<float>(g.emissiveFactor[1]) * strength,
            static_cast<float>(g.emissiveFactor[2]) * strength, 1.0f };
        if (g.emissiveTexture.Present()) bind(desc.emissive, g.emissiveTexture, 3);

        if (g.alphaMode == slab::mg::AlphaMode::Mask) {
            desc.blendState = BlendState::BLEND_STATE_MASK;
            desc.alphaCutoff = static_cast<float>(g.alphaCutoff);
        } else if (g.alphaMode == slab::mg::AlphaMode::Blend) {
            desc.blendState = BlendState::BLEND_STATE_BLEND;
        } else {
            desc.diffuseColor.w = 1.0f;
            desc.opacity.factor = 1.0f;
        }
        desc.forceDoubleSided = g.twoSided;
        desc.uvTransform.offset = { static_cast<float>(g.textureTransform.offset[0]), static_cast<float>(g.textureTransform.offset[1]) };
        desc.uvTransform.scale = { static_cast<float>(g.textureTransform.scale[0]), static_cast<float>(g.textureTransform.scale[1]) };
        desc.uvTransform.rotation = static_cast<float>(g.textureTransform.rotation);

        const auto toOpenPBR = [&] {
            if (desc.materialModel == MaterialModel::OpenPBR) return;
            desc.openPBR = TranslateLegacyMaterialDescriptionToOpenPBR(desc);
            desc.materialModel = MaterialModel::OpenPBR;
        };
        if (g.unlit) {
            // The base colour is the emission, through the base colour's texture; no diffuse, no specular, no normal map, no occlusion.
            desc.emissiveColor = { desc.diffuseColor.x, desc.diffuseColor.y, desc.diffuseColor.z, 1.0f };
            desc.emissive = desc.baseColor;
            desc.emissive.factor = 1.0f;
            desc.emissive.channels.resize(3);
            desc.diffuseColor = { 0.0f, 0.0f, 0.0f, desc.diffuseColor.w };
            desc.metallic.factor = 0.0f;
            desc.resolvedSpecularF0 = { 0.0f, 0.0f, 0.0f };
            desc.normal.texture = nullptr;
            desc.invertNormalGreen = false;
            desc.aoMap.texture = nullptr;
        } else {
            // KHR_materials_ior and KHR_materials_specular: F0 = min(F0(ior) x specularColorFactor, 1) x specularFactor. The defaults
            // keep the description's 0.04 as stored.
            if (g.ior != 1.5 || g.specularFactor != 1.0 || g.specularColorFactor != std::array<double, 3>{ 1.0, 1.0, 1.0 }) {
                const float ior = (std::max)(static_cast<float>(g.ior), 1.0f);
                const float f = (ior - 1.0f) / (ior + 1.0f);
                const float iorF0 = f * f;
                const float specularFactor = std::clamp(static_cast<float>(g.specularFactor), 0.0f, 1.0f);
                const DirectX::XMFLOAT3 color = f3(g.specularColorFactor);
                desc.resolvedSpecularF0 = {
                    (std::min)(iorF0 * (std::max)(color.x, 0.0f), 1.0f) * specularFactor,
                    (std::min)(iorF0 * (std::max)(color.y, 0.0f), 1.0f) * specularFactor,
                    (std::min)(iorF0 * (std::max)(color.z, 0.0f), 1.0f) * specularFactor };
            }
            if (g.clearcoat && g.clearcoatFactor > 0.0) {
                toOpenPBR();
                desc.openPBR.coatWeight = static_cast<float>(g.clearcoatFactor);
                desc.openPBR.coatRoughness = static_cast<float>(g.clearcoatRoughnessFactor);
                desc.openPBR.coatIor = 1.5f;
                desc.openPBR.coatColor = { 1.0f, 1.0f, 1.0f };
                if (g.clearcoatTexture.Present()) bind(desc.openPBRTextures.coatWeight, g.clearcoatTexture, 1);
                if (g.clearcoatRoughnessTexture.Present()) bind(desc.openPBRTextures.coatRoughness, g.clearcoatRoughnessTexture, 1);
            }
            if (g.sheen) {
                toOpenPBR();
                desc.openPBR.fuzzWeight = 1.0f;
                desc.openPBR.fuzzColor = f3(g.sheenColorFactor);
                desc.openPBR.fuzzRoughness = static_cast<float>(g.sheenRoughnessFactor);
                if (g.sheenColorTexture.Present()) bind(desc.openPBRTextures.fuzzColor, g.sheenColorTexture, 3);
                if (g.sheenRoughnessTexture.Present()) bind(desc.openPBRTextures.fuzzRoughness, g.sheenRoughnessTexture, 1);
            }
            if (g.glint) {
                desc.glintEnabled = true;
                desc.glint.density = static_cast<float>(g.glintDensity);
                desc.glint.microRoughness = static_cast<float>(g.glintMicroRoughness);
                desc.glint.filterWidth = static_cast<float>(g.glintFilterWidth);
            }
            desc.extensionKind.name = g.kindName;
            for (const double value : g.kindParameters) desc.extensionKind.parameters.push_back(static_cast<float>(value));
            if (g.transmissionFactor > 0.0) {
                toOpenPBR();
                desc.openPBR.transmissionWeight = static_cast<float>(g.transmissionFactor);
                desc.openPBR.transmissionColor = f3(g.attenuationColor);
                desc.openPBR.transmissionDepth = static_cast<float>(g.attenuationDistance);
                desc.openPBR.geometryThinWalled = g.thinWalled;
            }
        }
        return desc;
    }
}

std::shared_ptr<Material> Material::CreateFromGraphSource(const MaterialGraphSource& source, MaterialSourceFamily family) {
    if (source.kind != MaterialGraphSourceKind::Gltf) {
        // A USD network or document (OP9.6): the row is the importer's description of the same material (W121).
        MaterialDescription row = source.row ? *source.row : MaterialDescription{};
        row.sourceFamily = family;
        auto material = CreateShared(row);
        material->m_programSource.reset();
        material->m_graphSource = std::make_shared<MaterialGraphSource>(source);
        return material;
    }
    MaterialDescription row = GltfRowDescription(source);
    row.sourceFamily = family;
    auto material = CreateShared(row);
    auto graphSource = std::make_shared<MaterialGraphSource>(source);
    // The row's rule decides the sides (a base colour texture with alpha draws both), and the program follows the row.
    graphSource->gltf.twoSided = PickDescriptionDoubleSided(row);
    // BR_TEST_GLINT_ALL forces a glint on the row (CreateShared); the program follows it.
    if (material->m_programSource && material->m_programSource->glintEnabled && !graphSource->gltf.glint) {
        graphSource->gltf.glint = true;
        graphSource->gltf.glintDensity = material->m_programSource->glint.density;
    }
    material->m_programSource.reset();
    material->m_graphSource = std::move(graphSource);
    return material;
}

void Material::SetUvTransform(const MaterialUvTransform& transform)
{
    m_uvTransform = transform;
    BuildMaterialUvTransformGpu(transform, m_materialData.uvTransformLinearDelta, m_materialData.uvTransformOffset);
    // The transform is part of the coverage the micromaps are baked from.
    m_materialData.ommIdentity = br::render::MaterialCoverageOmmIdentity(br::render::DescriptionMaterialCoverage(*this));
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
    if (m_graphSource && m_graphSource->kind == MaterialGraphSourceKind::Gltf) {
        auto edited = std::make_shared<MaterialGraphSource>(*m_graphSource);
        edited->gltf.baseColorFactor = { color.x, color.y, color.z, edited->gltf.baseColorFactor[3] };
        m_graphSource = std::move(edited);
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
    // A USD network's or document's images (OP9.6b): the program binds them, and the importer loads them apart from the row's
    // (a glTF source's are the row's own).
    if (m_graphSource && m_graphSource->kind != MaterialGraphSourceKind::Gltf) {
        for (const auto& [file, texture] : m_graphSource->textures) visitTexture(texture);
    }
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
    // The terrain's depth push (MaterialRasterFlagsDepthOffset; OP7.6b, R5's CS-1), while CLod's depth offset is set.
    float depthOffset = 0.0f;
    try {
        depthOffset = SettingsManager::GetInstance().getSettingGetter<float>(CLodRasterDepthOffsetSettingName)();
    } catch (const std::exception&) {
        depthOffset = 0.0f;
    }
    if (std::isfinite(depthOffset) && depthOffset > 0.0f) {
        m_materialData.materialFlags |= MaterialFlags::MATERIAL_DEPTH_OFFSET;
        m_technique.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsDepthOffset;
    }
    m_materialData.terrainSetIndex = index;
    m_materialData.reyesUvDensity.x = std::max(m_materialData.reyesUvDensity.x, 1.0f);
    m_materialData.reyesUvDensity.y = std::max(m_materialData.reyesUvDensity.y, 1.0f);
    if (m_materialData.geometricDisplacementEnabled != 0u) {
        m_materialData.materialFlags &= ~MaterialFlags::MATERIAL_PARALLAX;
        m_materialData.materialFlags |= MaterialFlags::MATERIAL_GEOMETRIC_DISPLACEMENT;
        m_technique.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsGeometricDisplacement;
    }
    else if (terrainParallaxCapable) {
        m_materialData.materialFlags |= MaterialFlags::MATERIAL_PARALLAX | MaterialFlags::MATERIAL_TEXTURED;
        m_materialData.materialFlags &= ~MaterialFlags::MATERIAL_GEOMETRIC_DISPLACEMENT;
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
            if (m_graphSource && m_graphSource->kind == MaterialGraphSourceKind::Gltf && !m_graphSource->gltf.normal.reconstructZ) {
                auto edited = std::make_shared<MaterialGraphSource>(*m_graphSource);
                edited->gltf.normal.reconstructZ = true;
                edited->gltf.normal.texture.channels = { 0, 1, 2, 3 };
                m_graphSource = std::move(edited);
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
