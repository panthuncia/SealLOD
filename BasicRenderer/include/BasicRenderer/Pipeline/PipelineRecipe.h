#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <rhi.h>

#include <BasicRenderer/Extensions/FrameEpochs.h>
#include <BasicRenderer/Extensions/RenderGraphExtensionRegistration.h>
#include "Render/RenderGraph/ModuleBindings.h"
#include "Resources/Resource.h"
#include "Resources/ResourceIdentifier.h"
#include "Resources/PixelBuffer.h"

namespace org { class RenderGraph; }

namespace br::pipeline {

enum class ResourceBindingOwnership : uint8_t {
    GraphOwned,
    Imported,
    ImportedOutput,
    Persistent,
    Exported,
};

enum class ResourceViewCapability : uint8_t {
    ShaderResource = 1u << 0u,
    UnorderedAccess = 1u << 1u,
    RenderTarget = 1u << 2u,
    DepthStencil = 1u << 3u,
};

struct ResourceBindingContract {
    ResourceBindingOwnership ownership = ResourceBindingOwnership::Imported;
    rhi::Format format = rhi::Format::Unknown;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint8_t requiredViews = 0u;
    rhi::ResourceAccessType initialAccess = rhi::ResourceAccessType::None;
    rhi::ResourceLayout initialLayout = rhi::ResourceLayout::Undefined;
    rhi::ResourceSyncState initialSync = rhi::ResourceSyncState::None;
    rhi::ResourceAccessType finalAccess = rhi::ResourceAccessType::None;
    rhi::ResourceLayout finalLayout = rhi::ResourceLayout::Undefined;
    rhi::ResourceSyncState finalSync = rhi::ResourceSyncState::None;
};

template<typename TResource>
struct ResourceSlot {
    org::ResourceIdentifier identifier;

    explicit ResourceSlot(org::ResourceIdentifier id)
        : identifier(std::move(id)) {}
};

struct ResourceBinding {
    std::shared_ptr<org::Resource> resource;
    ResourceBindingContract contract;
};

class ResourceBindings {
public:
    template<typename TResource>
    void Bind(
        const ResourceSlot<TResource>& slot,
        std::shared_ptr<TResource> resource,
        ResourceBindingContract contract = {}) {
        static_assert(std::is_base_of_v<org::Resource, TResource>);
        m_bindings.insert_or_assign(
            slot.identifier,
            ResourceBinding{ std::move(resource), contract });
    }

    template<typename TResource>
    std::shared_ptr<TResource> Find(const ResourceSlot<TResource>& slot) const {
        auto it = m_bindings.find(slot.identifier);
        if (it == m_bindings.end()) {
            return nullptr;
        }
        return std::dynamic_pointer_cast<TResource>(it->second.resource);
    }

    const ResourceBinding* Find(org::ResourceIdentifier id) const;
    bool Contains(org::ResourceIdentifier id) const;
    const std::unordered_map<org::ResourceIdentifier, ResourceBinding>& Entries() const { return m_bindings; }

private:
    std::unordered_map<org::ResourceIdentifier, ResourceBinding> m_bindings;
};

// In the order a recipe has its techniques, which is the order their passes are declared in (PipelineRecipe::AddInOrder).
enum class TechniqueId : uint8_t {
    FrameResources,
    BrdfIntegration,
    Environment,
    ClusterLod,
    ClusterLodAlpha,
    ClusterLodShadow,
    ClusterLodVoxel,
    CanonicalSurfaceResources,
    VisibilityMaterialBinning,
    TerrainRvt,
    MaterialEvaluation,
    Gtao,
    ClusteredLighting,
    PrimaryLighting,
    Reflections,
    PathTracing,
    Exposure,
    Upscaling,
    Bloom,
    Tonemapping,
    DebugOutput,
    DebugUi,
    DepthHistory,
    Present,
    // Point and spot lights sampled stochastically and shadowed by ray (docs/stochastic_lighting.md). Its passes come from a
    // graph extension placed before DeferredShadingPass, so its position in the recipe does not matter.
    StochasticDirectLighting,
};

enum class ReyesMode : uint8_t {
    Disabled,
    Enabled,
};

struct EmptyTechniqueOptions {};

struct ClusterLodOptions {
    ReyesMode reyes = ReyesMode::Enabled;
    // False keeps streaming and the shared CLod buffers but schedules no primary culling, raster or depth passes.
    bool primaryRasterization = true;
};

struct ClusterLodVoxelOptions {
    // Maximum records in each of the rigid and skinned queues. Each record is
    // currently 68 bytes, so the default bounds the pair to 136 MiB per CLod
    // variant instead of scaling both queues to the full visibility budget.
    uint32_t workRecordCapacity = 1u << 20;
};

struct ReflectionsOptions {
    bool screenSpace = false;
    bool rayTraced = false;
};

using TechniqueOptions = std::variant<EmptyTechniqueOptions, ClusterLodOptions, ClusterLodVoxelOptions, ReflectionsOptions>;

#define BR_DECLARE_PIPELINE_TECHNIQUE(Name, Value) \
    struct Name { \
        using Options = EmptyTechniqueOptions; \
        inline static constexpr TechniqueId Id = TechniqueId::Value; \
    }

BR_DECLARE_PIPELINE_TECHNIQUE(FrameResourcesTechnique, FrameResources);
BR_DECLARE_PIPELINE_TECHNIQUE(BrdfIntegrationTechnique, BrdfIntegration);
BR_DECLARE_PIPELINE_TECHNIQUE(EnvironmentTechnique, Environment);
struct ClusterLodTechnique {
    using Options = ClusterLodOptions;
    inline static constexpr TechniqueId Id = TechniqueId::ClusterLod;
};
struct ClusterLodAlphaTechnique {
    using Options = ClusterLodOptions;
    inline static constexpr TechniqueId Id = TechniqueId::ClusterLodAlpha;
};
struct ClusterLodShadowTechnique {
    using Options = ClusterLodOptions;
    inline static constexpr TechniqueId Id = TechniqueId::ClusterLodShadow;
};
struct ClusterLodVoxelTechnique {
    using Options = ClusterLodVoxelOptions;
    inline static constexpr TechniqueId Id = TechniqueId::ClusterLodVoxel;
};
BR_DECLARE_PIPELINE_TECHNIQUE(CanonicalSurfaceResourcesTechnique, CanonicalSurfaceResources);
BR_DECLARE_PIPELINE_TECHNIQUE(VisibilityMaterialBinningTechnique, VisibilityMaterialBinning);
BR_DECLARE_PIPELINE_TECHNIQUE(TerrainRvtTechnique, TerrainRvt);
BR_DECLARE_PIPELINE_TECHNIQUE(MaterialEvaluationTechnique, MaterialEvaluation);
BR_DECLARE_PIPELINE_TECHNIQUE(GtaoTechnique, Gtao);
BR_DECLARE_PIPELINE_TECHNIQUE(ClusteredLightingTechnique, ClusteredLighting);
BR_DECLARE_PIPELINE_TECHNIQUE(PrimaryLightingTechnique, PrimaryLighting);
BR_DECLARE_PIPELINE_TECHNIQUE(PathTracingTechnique, PathTracing);
struct ReflectionsTechnique {
    using Options = ReflectionsOptions;
    inline static constexpr TechniqueId Id = TechniqueId::Reflections;
};
BR_DECLARE_PIPELINE_TECHNIQUE(ExposureTechnique, Exposure);
BR_DECLARE_PIPELINE_TECHNIQUE(UpscalingTechnique, Upscaling);
BR_DECLARE_PIPELINE_TECHNIQUE(BloomTechnique, Bloom);
BR_DECLARE_PIPELINE_TECHNIQUE(TonemappingTechnique, Tonemapping);
BR_DECLARE_PIPELINE_TECHNIQUE(DebugOutputTechnique, DebugOutput);
BR_DECLARE_PIPELINE_TECHNIQUE(DebugUiTechnique, DebugUi);
BR_DECLARE_PIPELINE_TECHNIQUE(DepthHistoryTechnique, DepthHistory);
BR_DECLARE_PIPELINE_TECHNIQUE(PresentTechnique, Present);
BR_DECLARE_PIPELINE_TECHNIQUE(StochasticDirectLightingTechnique, StochasticDirectLighting);

#undef BR_DECLARE_PIPELINE_TECHNIQUE

struct TechniqueContract {
    std::vector<org::ResourceIdentifier> requiredInputs;
    std::vector<org::ResourceIdentifier> optionalInputs;
    std::vector<org::ResourceIdentifier> outputs;
};

class PipelineBuildContext {
public:
    using TechniqueCallback = std::function<void(TechniqueId, const TechniqueOptions&)>;

    PipelineBuildContext(
        org::RenderGraph& graph,
        const ResourceBindings& bindings,
        TechniqueCallback buildTechnique = {},
        TechniqueCallback registerExtensions = {})
        : m_graph(&graph)
        , m_bindings(bindings)
        , m_buildTechnique(std::move(buildTechnique))
        , m_registerExtensions(std::move(registerExtensions)) {}
    // A context with no graph: extension registration, which happens before the graphs that make the extensions exist.
    PipelineBuildContext(
        const ResourceBindings& bindings,
        TechniqueCallback buildTechnique,
        TechniqueCallback registerExtensions)
        : m_bindings(bindings)
        , m_buildTechnique(std::move(buildTechnique))
        , m_registerExtensions(std::move(registerExtensions)) {}

    org::RenderGraph& Graph() const {
        if (!m_graph) throw std::logic_error("Pipeline build context has no graph (extension registration)");
        return *m_graph;
    }
    bool HasGraph() const noexcept { return m_graph != nullptr; }
    const ResourceBindings& Bindings() const { return m_bindings; }
    void BuildTechnique(TechniqueId id, const TechniqueOptions& options) const {
        if (!m_buildTechnique) {
            throw std::logic_error("Pipeline build context has no technique builder");
        }
        m_buildTechnique(id, options);
    }
    void RegisterTechniqueExtensions(TechniqueId id, const TechniqueOptions& options) const {
        if (m_registerExtensions) {
            m_registerExtensions(id, options);
        }
    }

    template<typename TResource>
    std::shared_ptr<TResource> Require(const ResourceSlot<TResource>& slot) const {
        auto resource = m_bindings.Find(slot);
        if (!resource) {
            throw std::runtime_error("Required pipeline resource is not bound: " + slot.identifier.ToString());
        }
        return resource;
    }

    template<typename TResource, typename TFactory>
    std::shared_ptr<TResource> GetOrCreateOutput(
        const ResourceSlot<TResource>& slot,
        TFactory&& factory) const {
        auto resource = m_bindings.Find(slot);
        if (!resource) {
            resource = std::invoke(std::forward<TFactory>(factory));
        }
        if (!resource) {
            throw std::runtime_error("Pipeline output factory returned null: " + slot.identifier.ToString());
        }
        RegisterOutput(slot.identifier, resource);
        return resource;
    }

private:
    void RegisterOutput(const org::ResourceIdentifier& id, std::shared_ptr<org::Resource> resource) const;

    org::RenderGraph* m_graph = nullptr;
    const ResourceBindings& m_bindings;
    TechniqueCallback m_buildTechnique;
    TechniqueCallback m_registerExtensions;
};

class IRenderTechnique {
public:
    virtual ~IRenderTechnique() = default;
    virtual TechniqueId Id() const = 0;
    virtual const TechniqueOptions& Options() const = 0;
    virtual void Describe(TechniqueContract&) const {}
    virtual void RegisterExtensions(PipelineBuildContext& context) const {
        context.RegisterTechniqueExtensions(Id(), Options());
    }
    virtual void Build(PipelineBuildContext& context) const {
        context.BuildTechnique(Id(), Options());
    }
};

template<typename TTechnique>
class ConfiguredRenderTechnique final : public IRenderTechnique {
public:
    explicit ConfiguredRenderTechnique(typename TTechnique::Options options)
        : m_options(std::move(options)) {}

    TechniqueId Id() const override { return TTechnique::Id; }
    const TechniqueOptions& Options() const override { return m_options; }

private:
    TechniqueOptions m_options;
};

struct TechniqueEntry {
    TechniqueId id = TechniqueId::FrameResources;
    TechniqueOptions options;
    std::shared_ptr<const IRenderTechnique> technique;
};

struct PipelineValidationResult {
    bool valid = true;
    std::vector<std::string> errors;
};

class PipelineRecipe {
public:
    template<typename TTechnique>
    PipelineRecipe& Add(typename TTechnique::Options options = {}) {
        Remove<TTechnique>();
        auto technique = std::make_shared<ConfiguredRenderTechnique<TTechnique>>(std::move(options));
        m_techniques.push_back(TechniqueEntry{ TTechnique::Id, technique->Options(), std::move(technique) });
        return *this;
    }

    // Add, placed where a recipe built with the technique has it (before the first technique that TechniqueId names after it):
    // for a technique added to a complete recipe, since the graph declares techniques in recipe order.
    template<typename TTechnique>
    PipelineRecipe& AddInOrder(typename TTechnique::Options options = {}) {
        Add<TTechnique>(std::move(options));
        const auto added = m_techniques.end() - 1;
        const auto place = std::find_if(m_techniques.begin(), added, [](const TechniqueEntry& entry) { return entry.id > TTechnique::Id; });
        std::rotate(place, added, m_techniques.end());
        return *this;
    }

    PipelineRecipe& AddTechnique(std::shared_ptr<const IRenderTechnique> technique);

    template<typename TTechnique>
    PipelineRecipe& Remove() {
        std::erase_if(m_techniques, [](const TechniqueEntry& entry) { return entry.id == TTechnique::Id; });
        return *this;
    }

    template<typename TTechnique>
    PipelineRecipe& Configure(typename TTechnique::Options options) {
        for (auto& entry : m_techniques) {
            if (entry.id == TTechnique::Id) {
                entry.options = std::move(options);
                entry.technique = std::make_shared<ConfiguredRenderTechnique<TTechnique>>(
                    std::get<typename TTechnique::Options>(entry.options));
                return *this;
            }
        }
        return Add<TTechnique>(std::move(options));
    }

    template<typename TTechnique>
    bool Contains() const {
        return Contains(TTechnique::Id);
    }

    template<typename TTechnique>
    typename TTechnique::Options Options() const {
        for (const auto& entry : m_techniques) {
            if (entry.id == TTechnique::Id) {
                if (const auto* options = std::get_if<typename TTechnique::Options>(&entry.options)) {
                    return *options;
                }
            }
        }
        return {};
    }

    bool Contains(TechniqueId id) const;
    // epoch: the frame epoch the extension's passes belong to (br::render::kVisibilityEpoch, ...; FrameEpochs.h). kNoFrameEpoch:
    // the extension is made into every frame graph and each pass takes the epoch of the pass it follows; for an extension that
    // adds no pass, so its resources (exports a pass of another extension writes) are in every epoch's graph that reads them.
    PipelineRecipe& AddExtension(std::string id, RenderGraphExtensionFactory factory, uint32_t epoch = br::render::kVisibilityEpoch);
    // As above, for a module: bindings map its logical resource names, symbolic anchors and epochs onto the renderer's
    // (org::ModuleBindings, OpenRenderGraph docs/module-bindings.md). The frame graph host applies them to each instance.
    PipelineRecipe& AddExtension(std::string id, RenderGraphExtensionFactory factory, uint32_t epoch, org::ModuleBindings bindings);
    PipelineRecipe& ClearExtensions();
    // Marks an added extension as one whose passes are valid in a path-traced frame (its anchors exist there), so
    // MakePathTracedRecipe keeps it. Extensions are dropped from path-traced recipes otherwise.
    PipelineRecipe& KeepExtensionWhenPathTraced(const std::string& id);
    // Drops every extension not marked by KeepExtensionWhenPathTraced.
    PipelineRecipe& RetainPathTracedExtensions();

    ResourceBindings& Bindings() { return m_bindings; }
    const ResourceBindings& Bindings() const { return m_bindings; }
    const std::vector<TechniqueEntry>& Techniques() const { return m_techniques; }
    const std::vector<std::pair<std::string, RenderGraphExtensionFactory>>& Extensions() const { return m_extensions; }
    // The frame epoch AddExtension gave the extension (kVisibilityEpoch for an id it does not know).
    uint32_t ExtensionEpoch(const std::string& id) const;
    // The bindings AddExtension gave the extension (empty for an id added without, or not known).
    org::ModuleBindings ExtensionBindings(const std::string& id) const;
    PipelineValidationResult Validate() const;

private:
    std::vector<TechniqueEntry> m_techniques;
    ResourceBindings m_bindings;
    std::vector<std::pair<std::string, RenderGraphExtensionFactory>> m_extensions;
    std::vector<std::pair<std::string, uint32_t>> m_extensionEpochs;
    std::vector<std::pair<std::string, org::ModuleBindings>> m_extensionBindings;
    std::vector<std::string> m_pathTracedExtensions;
};

namespace Slots {
    extern const ResourceSlot<org::PixelBuffer> EnvironmentCubemap;
    extern const ResourceSlot<org::PixelBuffer> EnvironmentPrefilteredCubemap;
}

// The demo's optional stages.
struct DemoPipelineOptions {
    // CLod's transparent geometry (ClusterLodAlphaTechnique: deep visibility or the transparency module's AVBOIT) from the start.
    // Without it a blended object has no pass that draws it, unless the renderer adds it on demand (Renderer::SetCLodAlphaOnDemand).
    bool clodAlpha = false;
    // Terrain RVT (TerrainRvtTechnique). CLod's Reyes passes read its resources, so a demo run with Reyes (the
    // clodDisableReyesRasterization setting off) needs it.
    bool terrainRvt = false;
    // CLod's voxels (ClusterLodVoxelTechnique). Without it, views draw the triangle branch of forked parts at every distance and nothing of
    // voxels that have no fork: for models made for voxel LOD.
    bool clodVoxels = false;
};
PipelineRecipe MakeBasicRendererDemoPipeline(DemoPipelineOptions options = {});
// The same scene and output stages, with path tracing in place of raster, material evaluation and deferred lighting.
PipelineRecipe MakePathTracedRecipe(const PipelineRecipe& base);
PipelineRecipe MakeSarpPipeline();
PipelineRecipe MakeGeometryMaterialProducerPipeline();

// Turns off what the backend cannot run, and says what and why, one line for each (none: the recipe is unchanged). The renderer
// applies it to every recipe it is given, so an application asks for the pipeline it wants whatever the backend.
std::vector<std::string> DropUnsupportedTechniques(PipelineRecipe& recipe, rhi::Backend backend);

} // namespace br::pipeline
