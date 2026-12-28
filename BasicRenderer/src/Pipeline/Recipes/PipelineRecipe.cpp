#include <BasicRenderer/Pipeline/PipelineRecipe.h>

#include <stdexcept>

#include <BasicRenderer/Extensions/BuiltinResources.h>
#include "Render/RenderGraph/RenderGraph.h"

namespace br::pipeline {

void PipelineBuildContext::RegisterOutput(const org::ResourceIdentifier& id, std::shared_ptr<org::Resource> resource) const
{
    Graph().RegisterResource(id, std::move(resource));
}

namespace {
bool HasRequiredView(uint8_t requiredViews, ResourceViewCapability capability)
{
    return (requiredViews & static_cast<uint8_t>(capability)) != 0u;
}

void ValidatePixelBufferBinding(
    org::ResourceIdentifier id,
    const ResourceBinding& binding,
    PipelineValidationResult& result)
{
    const auto texture = std::dynamic_pointer_cast<org::PixelBuffer>(binding.resource);
    if (!texture) {
        return;
    }

    const auto& contract = binding.contract;
    const auto& description = texture->GetDescription();
    const auto addError = [&](std::string detail) {
        result.errors.push_back("Incompatible pipeline resource binding " + id.ToString() + ": " + std::move(detail));
    };

    if (contract.format != rhi::Format::Unknown && texture->GetFormat() != contract.format) {
        addError("format does not match the declared contract");
    }
    if (contract.width != 0u && texture->GetWidth() != contract.width) {
        addError("width does not match the declared contract");
    }
    if (contract.height != 0u && texture->GetHeight() != contract.height) {
        addError("height does not match the declared contract");
    }
    if (HasRequiredView(contract.requiredViews, ResourceViewCapability::ShaderResource) && !description.hasSRV) {
        addError("shader-resource view is required");
    }
    if (HasRequiredView(contract.requiredViews, ResourceViewCapability::UnorderedAccess) && !description.hasUAV) {
        addError("unordered-access view is required");
    }
    if (HasRequiredView(contract.requiredViews, ResourceViewCapability::RenderTarget) && !description.hasRTV) {
        addError("render-target view is required");
    }
    if (HasRequiredView(contract.requiredViews, ResourceViewCapability::DepthStencil) && !description.hasDSV) {
        addError("depth-stencil view is required");
    }
}
}

const ResourceBinding* ResourceBindings::Find(org::ResourceIdentifier id) const
{
    auto it = m_bindings.find(id);
    return it == m_bindings.end() ? nullptr : &it->second;
}

bool ResourceBindings::Contains(org::ResourceIdentifier id) const
{
    return m_bindings.contains(id);
}

bool PipelineRecipe::Contains(TechniqueId id) const
{
    return std::ranges::any_of(m_techniques, [id](const TechniqueEntry& entry) { return entry.id == id; });
}

PipelineRecipe& PipelineRecipe::AddTechnique(std::shared_ptr<const IRenderTechnique> technique)
{
    if (!technique) {
        throw std::invalid_argument("Cannot add a null render technique");
    }
    const TechniqueId id = technique->Id();
    std::erase_if(m_techniques, [id](const TechniqueEntry& entry) { return entry.id == id; });
    m_techniques.push_back(TechniqueEntry{ id, technique->Options(), std::move(technique) });
    return *this;
}

PipelineRecipe& PipelineRecipe::AddExtension(std::string id, RenderGraphExtensionFactory factory, uint32_t epoch)
{
    if (!br::render::IsFrameEpoch(epoch) && epoch != br::render::kNoFrameEpoch)
        throw std::invalid_argument("PipelineRecipe::AddExtension: " + id + " has no frame epoch");
    m_extensionEpochs.emplace_back(id, epoch);
    m_extensions.emplace_back(std::move(id), std::move(factory));
    return *this;
}

PipelineRecipe& PipelineRecipe::AddExtension(std::string id, RenderGraphExtensionFactory factory, uint32_t epoch, org::ModuleBindings bindings)
{
    if (!br::render::IsFrameEpoch(epoch) && epoch != br::render::kNoFrameEpoch)
        throw std::invalid_argument("PipelineRecipe::AddExtension: " + id + " has no frame epoch");
    m_extensionBindings.emplace_back(id, std::move(bindings));
    return AddExtension(std::move(id), std::move(factory), epoch);
}

org::ModuleBindings PipelineRecipe::ExtensionBindings(const std::string& id) const
{
    for (const auto& [extension, bindings] : m_extensionBindings) {
        if (extension == id) return bindings;
    }
    return {};
}

uint32_t PipelineRecipe::ExtensionEpoch(const std::string& id) const
{
    for (const auto& [extension, epoch] : m_extensionEpochs) {
        if (extension == id) return epoch;
    }
    return br::render::kVisibilityEpoch;
}

PipelineRecipe& PipelineRecipe::ClearExtensions()
{
    m_extensions.clear();
    m_extensionEpochs.clear();
    m_extensionBindings.clear();
    return *this;
}

PipelineRecipe& PipelineRecipe::KeepExtensionWhenPathTraced(const std::string& id)
{
    if (std::find(m_pathTracedExtensions.begin(), m_pathTracedExtensions.end(), id) == m_pathTracedExtensions.end()) {
        m_pathTracedExtensions.push_back(id);
    }
    return *this;
}

PipelineRecipe& PipelineRecipe::RetainPathTracedExtensions()
{
    const auto dropped = [this](const std::string& id) {
        return std::find(m_pathTracedExtensions.begin(), m_pathTracedExtensions.end(), id) == m_pathTracedExtensions.end();
    };
    std::erase_if(m_extensions, [&](const auto& entry) { return dropped(entry.first); });
    std::erase_if(m_extensionEpochs, [&](const auto& entry) { return dropped(entry.first); });
    std::erase_if(m_extensionBindings, [&](const auto& entry) { return dropped(entry.first); });
    return *this;
}

PipelineValidationResult PipelineRecipe::Validate() const
{
    PipelineValidationResult result;
    std::unordered_set<TechniqueId> techniqueIds;
    for (const auto& entry : m_techniques) {
        if (!entry.technique) {
            result.errors.push_back("Pipeline technique has no implementation for id " +
                std::to_string(static_cast<uint32_t>(entry.id)));
        }
        if (!techniqueIds.insert(entry.id).second) {
            result.errors.push_back("Duplicate pipeline technique id " + std::to_string(static_cast<uint32_t>(entry.id)));
        }
    }

    std::unordered_set<std::string> extensionIds;
    for (const auto& [id, factory] : m_extensions) {
        if (id.empty()) {
            result.errors.emplace_back("Pipeline extension id cannot be empty");
        }
        else if (!extensionIds.insert(id).second) {
            result.errors.push_back("Duplicate pipeline extension id: " + id);
        }
        if (!factory) {
            result.errors.push_back("Pipeline extension factory is empty: " + id);
        }
    }

    for (const auto& [id, binding] : m_bindings.Entries()) {
        if (!binding.resource) {
            result.errors.push_back("Pipeline resource binding is null: " + id.ToString());
            continue;
        }
        ValidatePixelBufferBinding(id, binding, result);
    }

    const auto techniqueIndex = [&](TechniqueId id) -> std::optional<size_t> {
        for (size_t index = 0; index < m_techniques.size(); ++index) {
            if (m_techniques[index].id == id) return index;
        }
        return std::nullopt;
    };
    const auto requireBefore = [&](TechniqueId producer, TechniqueId consumer, std::string_view detail) {
        const auto producerIndex = techniqueIndex(producer);
        const auto consumerIndex = techniqueIndex(consumer);
        if (producerIndex && consumerIndex && *producerIndex > *consumerIndex) {
            result.errors.emplace_back(detail);
        }
    };

    if (Contains<TerrainRvtTechnique>() && !Contains<VisibilityMaterialBinningTechnique>() && !Contains<PathTracingTechnique>()) {
        result.errors.emplace_back("Terrain RVT requires visibility material binning or path tracing");
    }
    if (Contains<PathTracingTechnique>()) {
        if (!Contains<ClusterLodTechnique>()) {
            result.errors.emplace_back("Path tracing requires the CLod technique, which builds its BVH");
        }
        if (!Contains<CanonicalSurfaceResourcesTechnique>()) {
            result.errors.emplace_back("Path tracing requires canonical surface resources");
        }
        if (Contains<PrimaryLightingTechnique>()) {
            result.errors.emplace_back("Path tracing replaces primary lighting");
        }
    }
    if (Contains<VisibilityMaterialBinningTechnique>()) {
        if (!Contains<ClusterLodTechnique>()) {
            result.errors.emplace_back("Visibility material binning requires the CLod visibility variant");
        }
    }
    if ((Contains<ClusterLodAlphaTechnique>() || Contains<ClusterLodShadowTechnique>()) &&
        !Contains<ClusterLodTechnique>()) {
        result.errors.emplace_back("CLod alpha and shadow techniques require the CLod visibility technique");
    }
    if (Contains<ClusterLodVoxelTechnique>() && !Contains<ClusterLodTechnique>()) {
        result.errors.emplace_back("CLod voxel rasterization requires the CLod visibility technique");
    }
    if (Contains<ClusterLodVoxelTechnique>() &&
        Options<ClusterLodVoxelTechnique>().workRecordCapacity == 0u) {
        result.errors.emplace_back("CLod voxel rasterization work-record capacity must be greater than zero");
    }
    if (Contains<StochasticDirectLightingTechnique>()) {
        if (!Contains<ClusterLodTechnique>()) {
            result.errors.emplace_back("Stochastic direct lighting requires the CLod technique, which builds its BVH");
        }
        if (!Contains<PrimaryLightingTechnique>()) {
            result.errors.emplace_back("Stochastic direct lighting requires primary lighting, which adds its result");
        }
        if (!Contains<ClusteredLightingTechnique>()) {
            result.errors.emplace_back("Stochastic direct lighting requires clustered lighting, which supplies its candidate lights");
        }
    }
    if (Contains<MaterialEvaluationTechnique>() && !Contains<CanonicalSurfaceResourcesTechnique>()) {
        result.errors.emplace_back("Material evaluation requires canonical surface resources");
    }
    if (Contains<GtaoTechnique>() && !Contains<CanonicalSurfaceResourcesTechnique>()) {
        result.errors.emplace_back("GTAO requires canonical surface resources");
    }
    if (Contains<PrimaryLightingTechnique>() && !Contains<CanonicalSurfaceResourcesTechnique>()) {
        result.errors.emplace_back("Primary lighting requires canonical surface resources");
    }
    if (Contains<ExposureTechnique>() && !Contains<PrimaryLightingTechnique>() && !Contains<PathTracingTechnique>()) {
        result.errors.emplace_back("Exposure requires primary lighting or path tracing output");
    }
    if (Contains<UpscalingTechnique>() && !Contains<PrimaryLightingTechnique>() && !Contains<PathTracingTechnique>()) {
        result.errors.emplace_back("Upscaling requires primary lighting or path tracing output");
    }
    if (Contains<TonemappingTechnique>() && !Contains<UpscalingTechnique>()) {
        result.errors.emplace_back("Tonemapping currently requires the upscaling output");
    }
    if (Contains<PresentTechnique>() && !Contains<TonemappingTechnique>()) {
        result.errors.emplace_back("Presentation currently requires tonemapping");
    }

    requireBefore(TechniqueId::FrameResources, TechniqueId::CanonicalSurfaceResources,
        "Frame resources must precede canonical surface resources");
    requireBefore(TechniqueId::ClusterLod, TechniqueId::CanonicalSurfaceResources,
        "CLod visibility must precede canonical surface construction");
    requireBefore(TechniqueId::CanonicalSurfaceResources, TechniqueId::VisibilityMaterialBinning,
        "Canonical surface resources must precede visibility material binning");
    requireBefore(TechniqueId::VisibilityMaterialBinning, TechniqueId::TerrainRvt,
        "Visibility material binning must precede terrain RVT");
    requireBefore(TechniqueId::VisibilityMaterialBinning, TechniqueId::MaterialEvaluation,
        "Visibility material binning must precede material evaluation");
    requireBefore(TechniqueId::TerrainRvt, TechniqueId::MaterialEvaluation,
        "Terrain RVT must precede material evaluation");
    requireBefore(TechniqueId::CanonicalSurfaceResources, TechniqueId::PrimaryLighting,
        "Canonical surface resources must precede primary lighting");
    requireBefore(TechniqueId::Environment, TechniqueId::PrimaryLighting,
        "Environment preparation must precede primary lighting");
    requireBefore(TechniqueId::Gtao, TechniqueId::PrimaryLighting,
        "Ambient occlusion must precede primary lighting");
    requireBefore(TechniqueId::ClusteredLighting, TechniqueId::PrimaryLighting,
        "Clustered lighting must precede primary lighting");
    requireBefore(TechniqueId::PrimaryLighting, TechniqueId::Exposure,
        "Primary lighting must precede exposure");
    requireBefore(TechniqueId::PrimaryLighting, TechniqueId::Upscaling,
        "Primary lighting must precede upscaling");
    requireBefore(TechniqueId::Upscaling, TechniqueId::Tonemapping,
        "Upscaling must precede tonemapping");
    requireBefore(TechniqueId::Tonemapping, TechniqueId::Present,
        "Tonemapping must precede presentation");

    result.valid = result.errors.empty();
    return result;
}

namespace Slots {
const ResourceSlot<org::PixelBuffer> EnvironmentCubemap{ Builtin::Environment::CurrentCubemap };
const ResourceSlot<org::PixelBuffer> EnvironmentPrefilteredCubemap{ Builtin::Environment::CurrentPrefilteredCubemap };
}

namespace {
PipelineRecipe MakeStandardPipeline(
    bool terrainRvt,
    ReyesMode reyes,
    bool clodAlpha,
    bool clodShadows,
    std::optional<ClusterLodVoxelOptions> clodVoxel)
{
    PipelineRecipe recipe;
    recipe.Add<FrameResourcesTechnique>()
        .Add<BrdfIntegrationTechnique>()
        .Add<EnvironmentTechnique>()
        .Add<ClusterLodTechnique>(ClusterLodOptions{
            .reyes = reyes });
    if (clodAlpha) {
        recipe.Add<ClusterLodAlphaTechnique>(ClusterLodOptions{ .reyes = reyes });
    }
    if (clodShadows) {
        recipe.Add<ClusterLodShadowTechnique>(ClusterLodOptions{ .reyes = reyes });
    }
    if (clodVoxel) {
        recipe.Add<ClusterLodVoxelTechnique>(*clodVoxel);
    }
    recipe.Add<CanonicalSurfaceResourcesTechnique>()
        .Add<VisibilityMaterialBinningTechnique>();
    if (terrainRvt) {
        recipe.Add<TerrainRvtTechnique>();
    }
    recipe.Add<MaterialEvaluationTechnique>()
        .Add<GtaoTechnique>()
        .Add<ClusteredLightingTechnique>()
        .Add<PrimaryLightingTechnique>()
        .Add<ReflectionsTechnique>()
        .Add<ExposureTechnique>()
        .Add<UpscalingTechnique>()
        .Add<BloomTechnique>()
        .Add<TonemappingTechnique>()
        .Add<DebugOutputTechnique>()
        .Add<DebugUiTechnique>()
        .Add<DepthHistoryTechnique>()
        .Add<PresentTechnique>();
    return recipe;
}
}

PipelineRecipe MakePathTracedRecipe(const PipelineRecipe& base)
{
    PipelineRecipe recipe = base;
    recipe.Remove<ClusterLodAlphaTechnique>()
        .Remove<ClusterLodShadowTechnique>()
        .Remove<ClusterLodVoxelTechnique>()
        .Remove<VisibilityMaterialBinningTechnique>()
        .Remove<MaterialEvaluationTechnique>()
        .Remove<GtaoTechnique>()
        .Remove<ClusteredLightingTechnique>()
        .Remove<PrimaryLightingTechnique>()
        .Remove<ReflectionsTechnique>()
        .Remove<StochasticDirectLightingTechnique>()
        .Remove<DepthHistoryTechnique>();
    recipe.Configure<ClusterLodTechnique>(ClusterLodOptions{ .reyes = ReyesMode::Disabled, .primaryRasterization = false });

    // Recipe order is pass order, so the stages that read path tracing's output move after it.
    const bool exposure = recipe.Contains<ExposureTechnique>();
    const bool upscaling = recipe.Contains<UpscalingTechnique>();
    const bool bloom = recipe.Contains<BloomTechnique>();
    const bool tonemapping = recipe.Contains<TonemappingTechnique>();
    const bool debugOutput = recipe.Contains<DebugOutputTechnique>();
    const bool debugUi = recipe.Contains<DebugUiTechnique>();
    const bool present = recipe.Contains<PresentTechnique>();
    recipe.Remove<ExposureTechnique>().Remove<UpscalingTechnique>().Remove<BloomTechnique>().Remove<TonemappingTechnique>()
        .Remove<DebugOutputTechnique>().Remove<DebugUiTechnique>().Remove<PresentTechnique>();
    recipe.Add<PathTracingTechnique>();
    if (exposure) recipe.Add<ExposureTechnique>();
    if (upscaling) recipe.Add<UpscalingTechnique>();
    if (bloom) recipe.Add<BloomTechnique>();
    if (tonemapping) recipe.Add<TonemappingTechnique>();
    if (debugOutput) recipe.Add<DebugOutputTechnique>();
    if (debugUi) recipe.Add<DebugUiTechnique>();
    if (present) recipe.Add<PresentTechnique>();

    // Wind and grass anchor on raster passes, which would silently misorder without them, and neither is traced yet. An
    // extension whose anchors exist in a path-traced frame says so with KeepExtensionWhenPathTraced.
    recipe.RetainPathTracedExtensions();
    return recipe;
}

constexpr ClusterLodVoxelOptions kClodVoxels{ .workRecordCapacity = 1u << 20 };

PipelineRecipe MakeBasicRendererDemoPipeline(DemoPipelineOptions options)
{
    return MakeStandardPipeline(options.terrainRvt, ReyesMode::Disabled, options.clodAlpha, true, options.clodVoxels ? std::optional(kClodVoxels) : std::nullopt);
}

PipelineRecipe MakeSarpPipeline()
{
    return MakeStandardPipeline(
        true,
        ReyesMode::Enabled,
        true,
        true,
        kClodVoxels);
}

std::vector<std::string> DropUnsupportedTechniques(PipelineRecipe& recipe, rhi::Backend backend)
{
    std::vector<std::string> dropped;
    if (backend != rhi::Backend::Vulkan) return dropped;
    // Both have compute shaders that DXC cannot compile to valid SPIR-V (HelperInvocation outside a fragment shader), so a frame
    // graph with either fails to build.
    bool reyes = false;
    const auto disableReyes = [&]<typename TTechnique>() {
        if (!recipe.Contains<TTechnique>()) return;
        auto options = recipe.Options<TTechnique>();
        if (options.reyes == ReyesMode::Disabled) return;
        options.reyes = ReyesMode::Disabled;
        recipe.Configure<TTechnique>(options);
        reyes = true;
    };
    disableReyes.template operator()<ClusterLodTechnique>();
    disableReyes.template operator()<ClusterLodAlphaTechnique>();
    disableReyes.template operator()<ClusterLodShadowTechnique>();
    if (reyes) dropped.emplace_back("Reyes is not available on Vulkan");
    if (recipe.Contains<TerrainRvtTechnique>()) {
        recipe.Remove<TerrainRvtTechnique>();
        dropped.emplace_back("Terrain RVT is not available on Vulkan");
    }
    return dropped;
}

PipelineRecipe MakeGeometryMaterialProducerPipeline()
{
    PipelineRecipe recipe;
    recipe.Add<FrameResourcesTechnique>()
        .Add<ClusterLodTechnique>(ClusterLodOptions{ .reyes = ReyesMode::Enabled })
        .Add<ClusterLodAlphaTechnique>(ClusterLodOptions{ .reyes = ReyesMode::Enabled })
        .Add<ClusterLodShadowTechnique>(ClusterLodOptions{ .reyes = ReyesMode::Enabled })
        .Add<CanonicalSurfaceResourcesTechnique>()
        .Add<VisibilityMaterialBinningTechnique>()
        .Add<TerrainRvtTechnique>()
        .Add<MaterialEvaluationTechnique>();
    return recipe;
}

} // namespace br::pipeline
