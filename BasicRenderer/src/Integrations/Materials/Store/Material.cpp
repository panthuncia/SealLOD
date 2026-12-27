#include <stdexcept>
#include "BasicRenderer/Assets/Material.h"
#include "Assets/Textures/TextureFactory.h"
#include "Runtime/Resources/ResourceManager.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include "Runtime/Settings/SettingsManager.h"
#include <ORGClusterLOD/Runtime/CLodCommon.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <string>
#include <spdlog/spdlog.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include "Utilities/Utilities.h"
#include <BasicRenderer/Assets/MaterialFlags.h>
#include <BasicRenderer/Assets/MaterialCoverage.h>
#include "Resources/PixelBuffer.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include <ORGMaterials/Graph/MaterialRow.h>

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

TechniqueDescriptor PickTechnique(const MaterialDescription& d) {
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
			tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsAlphaTest; // its sides are the description's, as for an opaque one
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

    // SARP_HEIGHT_ATLAS_STREAMING: on unless set to turn it off ("0", "false", "no", "off").
    bool ReadHeightAtlasStreamingEnabled() {
        return !br::runtime::renderer_settings::ReadFalsyEnvironmentFlag("SARP_HEIGHT_ATLAS_STREAMING");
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
    // The record flags a graph-sourced row's pixels store besides its surface flags (MaterialManager::CaptureMaterialData: metallic
    // workflow 8, coat 9, fuzz 10, glint 12). A glTF source's from its arguments, as its factors give them; a network's or
    // document's from its surface, as the proxy's arguments have it (EvaluateProxyArguments). No shading reads them.
    uint32_t GraphSourceRecordFlags(const MaterialGraphSource& source, const org::materials::graph::library::OpenPBRSurfaceArguments& surface) {
        if (source.kind == MaterialGraphSourceKind::Gltf) {
            const org::materials::graph::library::GltfMaterialArguments& g = source.gltf;
            if (g.unlit) return g.glint ? (1u << 12u) : 0u;
            return (g.metallicFactor > 0.0 ? (1u << 8u) : 0u) | (g.clearcoat && g.clearcoatFactor > 0.0 ? (1u << 9u) : 0u) |
                (g.sheen ? (1u << 10u) : 0u) | (g.glint ? (1u << 12u) : 0u);
        }
        return (surface.metalness > 0.0 ? (1u << 8u) : 0u) | (surface.coat ? (1u << 9u) : 0u) | (surface.fuzz ? (1u << 10u) : 0u) |
            (surface.glint ? (1u << 12u) : 0u);
    }

    TechniqueDescriptor TechniqueFromRowTraits(const org::materials::graph::MaterialRowTraits& traits) {
        TechniqueDescriptor tech{};
        // Every material casts shadow map shadows but one that transmits (D168; castsDepthShadow says how much): the shadow maps hold depth only, so it would
        // cast an opaque shadow, which also overrides the ray traced sun shadow that lets its light through (deferred combines
        // the two by max). It casts no shadow map shadow (W245).
        if (traits.castsDepthShadow) tech.passes.insert(Engine::Primary::ShadowMapsPass);
        if (traits.alphaMode == org::materials::graph::AlphaMode::Blend) {
            tech.alphaBlend = true;
            tech.passes.insert(Engine::Primary::OITAccumulationPass);
        } else {
            if (traits.alphaMode == org::materials::graph::AlphaMode::Mask) {
                tech.alphaTest = true;
                tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsAlphaTest;
            }
            tech.passes.insert(Engine::Primary::GBufferPass);
        }
        // The program states its sides (its raster key, BrMaterialProgramKeyFlags): an alpha test does not imply two sides here.
        if (traits.twoSided) tech.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsDoubleSided;
        return tech;
    }
}

std::shared_ptr<Material> Material::CreateFromGraphSource(const MaterialGraphSource& source, MaterialSourceFamily family) {
    // A Skyrim source is made from its row, the description its block states (W266), with its shader part and its Community
    // Shaders PBR record (OP11.5b; the row does not serialize it).
    if (source.kind == MaterialGraphSourceKind::Skyrim && source.row) {
        if (source.skyrim.pbr.Present() && !source.row->skyrimPbr) {
            MaterialDescription row = *source.row;
            row.skyrimPbr = std::make_shared<const org::materials::skyrim::CommunityShadersPbrInputs>(source.skyrim.pbr);
            return CreateSkyrimShared(row, family, &source.skyrim.shader, source.bindFamilyMaximal);
        }
        return CreateSkyrimShared(*source.row, family, &source.skyrim.shader, source.bindFamilyMaximal);
    }
    if (source.row && GraphSourceRendersFromRow(source, *source.row)) return CreateShared(*source.row, family);
    auto graphSource = std::make_shared<MaterialGraphSource>(source);
    if (graphSource->kind == MaterialGraphSourceKind::Gltf) {
        org::materials::graph::library::GltfMaterialArguments& g = graphSource->gltf;
        // BR_TEST_GLINT_ALL gives every material a glint of that density.
        if (const float density = TestForcedGlintDensity(); density > 0.0f && !g.glint) {
            g.glint = true;
            g.glintDensity = density;
        }
    }

    // The row from the graph the program compiles from (org::materials::graph::DeriveMaterialRowTraits): its
    // alpha mode, sides and images. A network the walker refuses or a document that does not load has an empty graph: an opaque
    // row (the program's proxy is opaque too) with the source's sides.
    const br::materials::MaterialDescriptionGraph converted = br::materials::BuildMaterialGraphSourceGraph(*graphSource);
    const org::materials::graph::MaterialRowTraits traits = org::materials::graph::DeriveMaterialRowTraits(converted.graph);

    uint32_t flags = MaterialFlags::MATERIAL_PBR;
    if (traits.alphaMode == org::materials::graph::AlphaMode::Mask) flags |= MaterialFlags::MATERIAL_ALPHA_TEST;
    if (traits.twoSided) flags |= MaterialFlags::MATERIAL_DOUBLE_SIDED;
    if (!traits.images.empty()) flags |= MaterialFlags::MATERIAL_TEXTURED;
    const std::string name = graphSource->kind == MaterialGraphSourceKind::Gltf ? graphSource->gltf.name
        : graphSource->row ? graphSource->row->name : graphSource->documentMaterial;
    auto material = std::shared_ptr<Material>(new Material(name, static_cast<MaterialFlags>(flags), static_cast<PSOFlags>(0u)));
    material->m_technique = TechniqueFromRowTraits(traits);
    material->m_sourceFamily = family;
    material->m_baseColorFactor = { 1.0f, 1.0f, 1.0f, 1.0f };
    material->m_emissiveFactor = { 0.0f, 0.0f, 0.0f, 1.0f };
    material->m_metallicFactor = 0.0f;
    material->m_roughnessFactor = 1.0f;
    MaterialData& data = material->m_materialData;
    // No fixed slots: until the program binds, the coverage row tests nothing (factor 1, no reads) and no micromap answers for it;
    // the bound program's coverage row (MaterialManager::ApplyContentCoverage) carries the reads and the micromap identity.
    data.baseColorFactor = material->m_baseColorFactor;
    data.emissiveFactor = material->m_emissiveFactor;
    data.metallicFactor = 0.0f;
    data.roughnessFactor = 1.0f;
    data.alphaCutoff = 0.5f;
    data.textureScale = 1.0f;
    data.ommIdentity = 0u;
    material->m_graphRecordFlags = GraphSourceRecordFlags(*graphSource, converted.arguments);
    // The importer's identity of the material (a network's or document's description carries it).
    if (graphSource->row) {
        const MaterialDescription& row = *graphSource->row;
        data.sourceMaterialId = { static_cast<std::uint32_t>(row.sourceMaterialIdentity), static_cast<std::uint32_t>(row.sourceMaterialIdentity >> 32u) };
        data.semanticFamily = row.semanticFamily;
        data.surfaceFlags = row.surfaceFlags;
        data.diagnosticReason = row.diagnosticReason;
        material->m_diagnosticReason = row.diagnosticReason;
        // A network that displaces by the row's height atlas: object Reyes' raster flag, range and UV set, as CreateShared sets
        // them from a description, and the atlas among the images the material references.
        if (graphSource->displacement && traits.displacement) {
            data.materialFlags |= MaterialFlags::MATERIAL_GEOMETRIC_DISPLACEMENT;
            data.heightMapScale = row.heightMapScale;
            data.geometricDisplacementMin = row.geometricDisplacementMin;
            data.geometricDisplacementMax = row.geometricDisplacementMax;
            data.geometricDisplacementEnabled = 1u;
            data.heightUvSetIndex = row.heightMap.uvSetIndex;
            data.objectSurfaceSamplingMode = static_cast<uint32_t>(row.objectSurfaceSamplingMode);
            material->m_heightUvSetIndex = row.heightMap.uvSetIndex;
            material->m_geometricDisplacementOptIn = row.geometricDisplacementOptIn;
            material->m_technique.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsGeometricDisplacement;
            if (row.heightMap.texture) {
                const std::string& path = row.heightMap.texture->Meta().filePath;
                graphSource->textures.emplace(path.empty() ? row.heightMap.sourcePath : path, row.heightMap.texture);
            }
        }
    }
    material->m_graphSource = std::move(graphSource);
    return material;
}

namespace {
    std::atomic<uint64_t> g_skyrimSources{ 0 };
    std::atomic<uint64_t> g_skyrimDescriptionFallbacks{ 0 };
    std::atomic<uint64_t> g_skyrimTechniqueDifferences{ 0 };

    std::string DescribeTechnique(const TechniqueDescriptor& t) {
        return std::format("blend {} test {} raster 0x{:x} passes {}", t.alphaBlend, t.alphaTest, static_cast<uint32_t>(t.rasterFlags),
            t.passes.size());
    }
}

std::shared_ptr<Material> Material::CreateSkyrimShared(const MaterialDescription& sourceDesc, MaterialSourceFamily family,
    const org::materials::skyrim::ShaderInputs* shader, bool bindFamilyMaximal) {
    MaterialDescription desc = sourceDesc;
    desc.sourceFamily = family;
    // BR_TEST_GLINT_ALL applies to the block as CreateShared applies it to a description.
    if (const float forcedGlintDensity = TestForcedGlintDensity(); forcedGlintDensity > 0.0f && !desc.glintEnabled) {
        desc.glintEnabled = true;
        desc.glint.density = forcedGlintDensity;
    }
    // The shader part: the caller's, else the one the description carries through a host's edits (MaterialDescription::skyrimShader;
    // W269 retired in OP11.4), else none (the bridge's default: the library lowers the surface part alone). It is resolved first:
    // the reads the block's graph makes depend on it (SkyrimArgumentsFromDescription's textures).
    // Test switch (OP11.4a): BR_TEST_SKYRIM_SHADER_OFF=1 drops every shader part, so the library lowers the surface part alone as
    // in OP11.2/OP11.3: an A/B of skyrim_base on one build and one cache generation (read at run time; no cache stores it).
    static const bool shaderOff = br::runtime::renderer_settings::ReadTruthyEnvironmentFlag("BR_TEST_SKYRIM_SHADER_OFF");
    if (shaderOff) {
        desc.skyrimShader.reset();
    } else if (shader) {
        desc.skyrimShader = std::make_shared<const org::materials::skyrim::ShaderInputs>(*shader);
    }
    // The row's flag traits from a lighting shader part (OP11.4b; SkyrimRowFlagsFor): vertex alpha, z-write and the decal bits, as
    // the NIF's flags state them, in place of the description's (a host's description may not carry them).
    if (desc.skyrimShader && br::materials::SkyrimRowFlagsApply()) {
        if (const auto flags = org::materials::skyrim::SkyrimRowFlagsFor(*desc.skyrimShader)) {
            desc.brniflyVertexAlpha = flags->vertexAlpha;
            desc.brniflyZBufferWrite = flags->zBufferWrite;
            desc.brniflyDecal = flags->decal;
            desc.brniflyDynamicDecal = flags->dynamicDecal;
        }
    }
    auto graphSource = std::make_shared<MaterialGraphSource>();
    std::optional<org::materials::skyrim::SkyrimMaterialArguments> arguments =
        br::materials::SkyrimArgumentsFromDescription(desc, &graphSource->textures);
    if (!arguments) {
        g_skyrimDescriptionFallbacks.fetch_add(1u, std::memory_order_relaxed);
        return CreateShared(desc);
    }
    if (desc.skyrimShader) {
        arguments->shader = br::materials::SkyrimShaderForTest(*desc.skyrimShader);
    }
    // The row is the description's (MaterialGraphSource's comment, W266): every fixed field, the identity and the description
    // coverage as CreateShared sets them. The program is the block's.
    std::shared_ptr<Material> material = CreateShared(desc);
    graphSource->kind = MaterialGraphSourceKind::Skyrim;
    graphSource->skyrim = std::move(*arguments);
    graphSource->bindFamilyMaximal = bindFamilyMaximal;
    graphSource->row = material->m_programSource;
    material->m_programSource.reset();

    // The technique the program's row traits give (rows from programs, Q4 (a)): its alpha mode, sides and displacement, compared
    // with the description's (PickTechnique) and a difference counted and logged. With a lighting shader part the program's is
    // taken (W267, OP11.4, provisional): its sides are the NIF's double-sided flag, as the engine draws them. Without one the
    // description's is kept (the bound program's raster key then replaces it, OP6.5, as for a description's row).
    const br::materials::MaterialDescriptionGraph converted = br::materials::BuildMaterialGraphSourceGraph(*graphSource);
    const org::materials::graph::MaterialRowTraits traits = org::materials::graph::DeriveMaterialRowTraits(converted.graph);
    TechniqueDescriptor technique = TechniqueFromRowTraits(traits);
    if (traits.displacement) technique.rasterFlags |= MaterialRasterFlags::MaterialRasterFlagsGeometricDisplacement;
    if (!(technique == material->m_technique) || technique.passes != material->m_technique.passes) {
        g_skyrimTechniqueDifferences.fetch_add(1u, std::memory_order_relaxed);
        spdlog::debug("Material '{}': its Skyrim program's technique ({}) differs from its description's ({})", desc.name,
            DescribeTechnique(technique), DescribeTechnique(material->m_technique));
    }
    if (graphSource->skyrim.shader.property == org::materials::skyrim::ShaderProperty::Lighting) {
        material->m_technique = technique;
    }
    material->m_graphSource = std::move(graphSource);
    g_skyrimSources.fetch_add(1u, std::memory_order_relaxed);
    return material;
}

Material::SkyrimCreationCounts Material::SkyrimCounts() {
    return { g_skyrimSources.load(std::memory_order_relaxed), g_skyrimDescriptionFallbacks.load(std::memory_order_relaxed),
        g_skyrimTechniqueDifferences.load(std::memory_order_relaxed) };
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
    if (m_graphSource && m_graphSource->kind == MaterialGraphSourceKind::Skyrim) {
        // The block's surface part is the description's (W266): edit the row as a description's source is edited above, and
        // take the block's values again from it (the shader part and the identity are kept).
        auto edited = std::make_shared<MaterialGraphSource>(*m_graphSource);
        if (edited->row) {
            auto row = std::make_shared<MaterialDescription>(*edited->row);
            if (row->materialModel == MaterialModel::OpenPBR) {
                row->openPBR.baseColor = color;
            } else {
                row->diffuseColor = { color.x, color.y, color.z, row->diffuseColor.w };
                row->baseColor.factor = 1.0f;
            }
            if (auto arguments = br::materials::SkyrimArgumentsFromDescription(*row)) {
                arguments->shader = edited->skyrim.shader;
                edited->skyrim = std::move(*arguments);
            }
            edited->row = std::move(row);
        }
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
    visitTexture(m_skyrimTextures.softLight.texture);
    visitTexture(m_skyrimTextures.environmentMask.texture);
    visitTexture(m_skyrimTextures.innerLayer.texture);
    visitTexture(m_skyrimTextures.backlight.texture);
    // A graph source's images (OP9.5, OP9.6b; CS1b): the program binds them, and a graph-sourced row has no fixed slots. A Skyrim
    // source's are its description's slots, visited above.
    if (m_graphSource && m_graphSource->kind != MaterialGraphSourceKind::Skyrim) {
        for (const auto& [file, texture] : m_graphSource->textures) visitTexture(texture);
    }
}

MaterialDescription Material::ToCacheDescription() const
{
    // A graph-sourced material has no description of its own: a network's or document's is the importer's (the USD manifest stores
    // it beside the source, version 13), a glTF source's names the material only (the scene cache stores its arguments).
    // A Skyrim source's row is the description's (W266): it is written back from the row's fields below, as a description's is.
    if (m_graphSource && m_graphSource->kind != MaterialGraphSourceKind::Skyrim) {
        MaterialDescription desc = m_graphSource->row ? *m_graphSource->row : MaterialDescription{};
        if (!m_graphSource->row) desc.name = m_name;
        for (TextureAndConstant* slot : { &desc.baseColor, &desc.normal, &desc.aoMap, &desc.heightMap, &desc.metallic, &desc.roughness,
                 &desc.emissive, &desc.opacity }) {
            if (slot->sourcePath.empty() && slot->texture) slot->sourcePath = slot->texture->Meta().filePath;
        }
        desc.sourceFamily = m_sourceFamily;
        return desc;
    }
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
    if (m_graphSource && m_graphSource->row) desc.opacity.channels = m_graphSource->row->opacity.channels;
    desc.opacity.uvSetIndex = m_opacityUvSetIndex;
    desc.opacity.sourcePath = sourcePathFor(m_opacitySourcePath, m_opacityTexture);
    desc.openPBR = m_openPBRMaterial;
    desc.openPBRTextures = m_openPBRTextures;
    desc.additionalTextures = m_additionalTextures;
    desc.skyrimTextures = m_skyrimTextures;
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
    desc.textureClampMode = m_textureClampMode;
    desc.skyrimShader = m_skyrimShader;
    desc.skyrimPbr = m_skyrimPbr;
    desc.brniflyVertexAlpha = m_brniflyVertexAlpha;
    desc.brniflyZBufferWrite = m_brniflyZBufferWrite;
    desc.brniflyDecal = m_brniflyDecal;
    desc.brniflyDynamicDecal = m_brniflyDynamicDecal;
    desc.brniflyModelSpaceNormals = m_brniflyModelSpaceNormals;
    desc.materialModel = m_materialModel;
    desc.sourceFamily = m_sourceFamily;
    // Each texture's colour space as it was loaded, so a cache that reloads the texture by path decodes it the same way (the USD
    // manifest: a raw-authored colour texture otherwise reloads as sRGB by its slot's default).
    for (TextureAndConstant* slot : { &desc.baseColor, &desc.normal, &desc.aoMap, &desc.heightMap, &desc.metallic, &desc.roughness,
             &desc.emissive, &desc.opacity, &desc.openPBRTextures.coatColor, &desc.openPBRTextures.coatWeight,
             &desc.openPBRTextures.coatRoughness, &desc.openPBRTextures.fuzzColor, &desc.openPBRTextures.fuzzWeight,
             &desc.openPBRTextures.fuzzRoughness, &desc.skyrimTextures.softLight, &desc.skyrimTextures.environmentMask,
             &desc.skyrimTextures.innerLayer, &desc.skyrimTextures.backlight }) {
        if (slot->texture && slot->sourceColorSpace == TextureSourceColorSpace::Default) {
            slot->sourceColorSpace = slot->texture->Meta().preferSRGB ? TextureSourceColorSpace::Srgb : TextureSourceColorSpace::Raw;
        }
    }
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
        depthOffset = SettingsManager::GetInstance().getSettingGetter<float>(org::clod::CLodRasterDepthOffsetSettingName)();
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
