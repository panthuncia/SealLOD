#pragma once

#include "ProceduralWind/DynamicWindGPU.h"
#include "ProceduralWind/ProceduralWindRuntime.h"
#include "ProceduralWind/WindSceneSource.h"

#include "Render/RenderGraph/ModuleBindings.h"
#include "Render/RenderGraph/RenderGraphExtension.h"

#include <array>
#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

namespace org { class RenderGraph; }
namespace org::modules { class IModuleHost; }

namespace br::wind {

struct WindTypeBlockCache;

// The resources wind imports from its host by logical name (ProceduralWindExtension::GetManifest). A host binds them in the
// ModuleBindings it registers the extension with (BasicRenderer: integration/basicrenderer BrWindBindings.h).
inline constexpr const char* kWindInSkinningInstances = "WindIn::SkinningInstances";       // the skinning instance table (OrgSkinningInstanceInfo rows), written
inline constexpr const char* kWindInBonePalette = "WindIn::BonePalette";                   // the forward skin matrices (bone palettes), written
inline constexpr const char* kWindInInverseSkinPalette = "WindIn::InverseSkinPalette";     // the inverse skin matrices, written
inline constexpr const char* kWindInInverseBindMatrices = "WindIn::InverseBindMatrices";   // optional: the inverse bind table (absent until the first pose)
inline constexpr const char* kWindInSkinnedPlacements = "WindIn::SkinnedPlacements";       // the skinned placement records
inline constexpr const char* kWindInActiveSkinnedPlacements = "WindIn::ActiveSkinnedPlacements"; // the active placement list
inline constexpr const char* kWindInLinearDepth = "WindIn::LinearDepth";                   // the main view's linear depth pyramid (last frame's in phase 1)
inline constexpr const char* kWindInInstanceDrawRecords = "WindIn::InstanceDrawRecords";   // optional: the instance draw records, declared for ordering
inline constexpr const char* kWindInPerMeshInstances = "WindIn::PerMeshInstances";         // optional: the per-mesh instances, declared for ordering
inline constexpr const char* kWindInPresentation = "WindIn::Presentation";                 // the presented colour the debug view draws over
// What the host's wind.scene.v1 and wind.view.v1 implementations read, in the host's layouts: the passes whose shaders include
// them declare these.
inline constexpr const char* kWindInInstanceTransforms = "WindIn::InstanceTransforms";     // the instance transform rows (wind.scene.v1)
inline constexpr const char* kWindInCameras = "WindIn::Cameras";                           // the camera rows (wind.view.v1)
inline constexpr const char* kWindInFrame = "WindIn::Frame";                               // optional: the host's per-frame constants (wind.view.v1)

// The resources wind owns and registers, which other modules and the host read (its exports). The manifest has no field for
// them, so they are listed here; a host binds each to its own name. The field (DynamicWindGPU.h) and the visible skeleton
// tables the host's culling reads.
inline constexpr const char* kWindVisibleSkeletons = "Wind::VisibleSkeletons";
inline constexpr const char* kWindVisibleSkeletonCounter = "Wind::VisibleSkeletonCounter";
inline constexpr const char* kWindVisibleSkeletonMembership = "Wind::VisibleSkeletonMembership";
inline constexpr std::array<const char*, 6> kWindExports = {
    kWindFieldSlice0, kWindFieldSlice1, kWindFrameState,
    kWindVisibleSkeletons, kWindVisibleSkeletonCounter, kWindVisibleSkeletonMembership,
};

// The prefix wind's shaders are named and included under: its shader root (ProceduralWindExtensionDesc::shaderDirectory).
inline constexpr std::string_view kWindShaderPrefix = "WindShaders/";
// The prefix of the host's implementations of wind's shader interfaces: the interface headers include them under it, and the
// host registers it for the folder its implementations are in.
inline constexpr std::string_view kWindHostShaderPrefix = "WindHost/";

// The shader interfaces wind's passes include (org::modules::IShaderInterfaceService): the host's HLSL and the defines it adds.
// The host implements each; without both, wind adds no passes. What that HLSL reads is wind's imports (kWindInInstanceTransforms,
// kWindInCameras, kWindInFrame), so the host registers no resources for them.
inline constexpr std::string_view kWindSceneInterface = "wind.scene.v1";
inline constexpr std::string_view kWindViewInterface = "wind.view.v1";

// The host setting the transient bone palette's capacity is read from (matrices; clamped to [1024, 1048576]).
inline constexpr std::string_view kWindTransientBoneCapacitySetting = "proceduralWindTransientBoneCapacity";

struct ProceduralWindExtensionDesc {
    // The staged wind shader directory (the one holding ProceduralWind.hlsl), registered as the "WindShaders/" shader root.
    // Empty: no root is registered, and the host resolves "WindShaders/" itself.
    std::filesystem::path shaderDirectory;
    // The host's scene. Without it wind adds no passes.
    std::shared_ptr<const IWindSceneSource> scene;
};

// The procedural wind passes of a frame graph, as a module. It names its host's resources by logical name (kWindIn*,
// GetManifest), registers its own under Wind:: (kWindExports), places its passes against symbolic anchors (vis.before-culling,
// vis.after-early-depth-downsample, vis.before-late-culling, vis.before-shadow-culling, post.after-tonemap) and the overlay
// epoch, and gets every host service from the org::modules::IModuleHost it is given: pipelines, shader interfaces, settings
// and readback. Before culling it uploads the field, resets the transient palette and activates, allocates and simulates the
// visible wind skeletons from last frame's depth (phase 1); after the early depth pyramid it does the same for what phase 1
// deferred (phase 2); its debug view draws the active skeletons in the overlay epoch.
class ProceduralWindExtension final : public org::IRenderGraphExtension {
public:
    // host: must outlive the extension. A service it lacks turns off what needs it, with one log line.
    ProceduralWindExtension(std::shared_ptr<ProceduralWindRuntime> runtime, org::modules::IModuleHost* host, ProceduralWindExtensionDesc desc);
    // Wind's context for its passes (src/ProceduralWindExtension.cpp).
    struct PassHost;

    const org::ModuleManifest* GetManifest() const override { return &m_manifest; }
    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& out) override;

private:
    std::shared_ptr<ProceduralWindRuntime> m_runtime;
    std::shared_ptr<const PassHost> m_host;
    // The wind skeletons' type blocks, shared by the graphs this extension builds passes for.
    std::shared_ptr<WindTypeBlockCache> m_typeBlocks;
    org::ModuleManifest m_manifest;
};

} // namespace br::wind
