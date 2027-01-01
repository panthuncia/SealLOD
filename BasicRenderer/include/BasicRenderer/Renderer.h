//
// Created by matth on 6/25/2024.
//

#ifndef DX12RENDERER_H
#define DX12RENDERER_H

#include <windows.h>
#include "Interfaces/IResourceProvider.h"
#include <chrono>
#include <cstdint>
#include <directxmath.h>
#include <string>
#include <utility>
#include <vector>
#include <memory>
#include <mutex>
#include <functional>
#include <filesystem>
#include <optional>
#include <span>
#include <array>
#include <atomic>
#include <stdexcept>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <flecs.h>

#include <rhi.h>
#include <BasicRenderer/Extensions/SettingAccess.h>

#include <BasicRenderer/Scene/Components.h>
#include <BasicRenderer/Scene/RendererComponents.h>
#include <BasicRenderer/Extensions/Input/InputManager.h>
#include "BasicRenderer/Runtime/Detail/DepthHistoryService.h"
#include <BasicRenderer/Streaming/SceneAssetRequestService.h>
#include <BasicRenderer/Streaming/StaticWorkloadRequestService.h>
#include <BasicRenderer/Streaming/StaticObjectRequestService.h>
#include <BasicRenderer/Streaming/StaticGeometryRequestService.h>
#include <BasicRenderer/Streaming/StaticMaterialRequestService.h>
#include <BasicScene/MovementState.h>
#include <BasicRenderer/Extensions/BuiltinResources.h>
#include <BasicRenderer/Extensions/RenderGraphExtensionRegistration.h>
#include "BasicRenderer/Runtime/Detail/FrameTimer.h"
#include "BasicRenderer/Runtime/Detail/FrameRevisions.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/FrameEpochs.h"
#include <BasicRenderer/Pipeline/RendererSettings.h>
#include <BasicRenderer/Pipeline/UpscalingTypes.h>
#include "BasicRenderer/Scene/SceneRenderBridge.h"
#include "BasicRenderer/Runtime/Detail/SceneSourceStateStore.h"
#include "BasicRenderer/Runtime/Detail/SceneEntityMaterializationService.h"
#include "BasicRenderer/Scene/SceneIngestionServices.h"
#include "BasicRenderer/Runtime/Detail/PoseInstanceRegistrationService.h"
#include "BasicRenderer/Runtime/Detail/SceneRenderableResidencyService.h"
#include "BasicRenderer/Pipeline/ShaderVariantRequestService.h"
#include <BasicRenderer/Pipeline/PipelineRecipe.h>
#include "BasicRenderer/Runtime/Detail/MaterialEvaluationBuildInputs.h"
#include <BasicRenderer/Extensions/ProducerPersistentState.h>
#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include <BasicRenderer/Streaming/LightStateArtifacts.h>
#include <BasicRenderer/Diagnostics/SamplingReadinessSnapshot.h>
#include <ORGModuleServices/Memory/BlockTrim.h>
#include <BasicRenderer/Runtime/VideoMemory.h>

struct ID3D12Resource;
class Scene;
class CLodVirtualShadowFrameTelemetryState;
struct PathTraceState;
namespace br::lens { class LensManager; class GhostFlareManager; }
namespace org::materials { class Module; struct OverlayBinding; }
namespace org::services { class FrameTransients; }
namespace org {
class DynamicResource;
class ExternalTextureResource;
class FramePlacementVersion;
class PixelBuffer;
class RenderGraph;
struct ScheduleTrace;
class GraphHost;
class Runtime;
struct IRenderGraphExtension;
struct UpdateExecutionContext;
}
class SettingsSnapshot;
struct LightGridShape;
namespace br::render {
struct FrameBuild;
struct MaterialProgramBinding;
struct FrameBuildInputs;
struct FrameBuildJob;
struct FrameBuildOutputs;
class FrameBuildWorker;
struct FrameInterface;
struct FramePassDeclaration;
struct ResolutionObjects;
class BrCLodInstanceChanges;
class DebugSceneSnapshotService;
class RendererFrameInputs;
class TextureJobGraph;
class EnvironmentJobGraph;
class RendererStatePublisher;
class RendererStateRequestService;
class BrModulePublicationService;
class StateBuildRetry;
class AsyncStateGraph;
class VersionedBufferFamily;
class VersionedBufferRuntime;
class RenderGraphIOService;
}
namespace br::telemetry { enum class CpuTaskDomain : uint8_t; }
namespace org::clod { class CLodClusterPlaces; class CLodStreamingSystem; }
class ObjectManager;
class LightManager;
class Environment;
class EnvironmentManager;
class SkeletonManager;
class TextureFactory;
class IndirectCommandBufferManager;
class ViewManager;
class MaterialManager;
class TerrainManager;
class MeshManager;
namespace br { class ReadbackManager; class FrameReadbackCaptures; }
namespace org::clod { class ICLodRayTracingSystem; }

namespace org::runtime {
class IUploadPolicyService;
class IStatisticsService;
}

namespace br::render {
// Keeps a Renderer::AddSceneMutationHook registration alive; destroying it removes the hook.
class SceneMutationSubscription {
public:
    SceneMutationSubscription() = default;
    explicit SceneMutationSubscription(std::function<void()> remove) : m_remove(std::move(remove)) {}
    SceneMutationSubscription(SceneMutationSubscription&& other) noexcept : m_remove(std::exchange(other.m_remove, nullptr)) {}
    SceneMutationSubscription& operator=(SceneMutationSubscription&& other) noexcept {
        if (this != &other) {
            Reset();
            m_remove = std::exchange(other.m_remove, nullptr);
        }
        return *this;
    }
    SceneMutationSubscription(const SceneMutationSubscription&) = delete;
    SceneMutationSubscription& operator=(const SceneMutationSubscription&) = delete;
    ~SceneMutationSubscription() { Reset(); }
    void Reset() {
        if (m_remove) std::exchange(m_remove, nullptr)();
    }

private:
    std::function<void()> m_remove;
};

struct SceneMutationHookOptions {
    // Waits for an asynchronous scene update still running from the previous frame, so the hook runs every frame.
    // Without it, a frame whose update is still running skips the hook.
    bool waitForInFlightSceneTask = true;
};
}

class DeferredFunctions {
public:
    // enqueue any void() callable
    void defer(std::function<void()> fn) {
        _queue.emplace_back(std::move(fn));
    }

    // invoke all, then clear
    void flush() {
        for (auto &fn : _queue)
            fn();
        _queue.clear();
    }

    bool empty() const { return _queue.empty(); }

private:
    std::vector<std::function<void()>> _queue;
};

class Renderer {
public:
    using SamplingReadinessSnapshot = br::render::SamplingReadinessSnapshot;

    Renderer();
    ~Renderer();

    // Starts Streamline's device-independent setup (about a second) in the background, for a later Initialize on
    // this thread. Does nothing when BASICRENDERER_DISABLE_STREAMLINE is set.
    static void PrewarmStreamline();
    void Initialize(HWND hwnd, UINT x_res, UINT y_res, br::pipeline::PipelineRecipe recipe);
    // Any thread (a window procedure's WM_SIZE): records the window's client size. The swapchain, the textures and the graphs
    // follow at the next frame's consolidation point, once for however many sizes arrived (M5 step 4).
    void RequestOutputSize(UINT newWidth, UINT newHeight);
    // Rebuilds every pipeline from the shader sources on disk at the next update, then the frame graph (the Reset input does the same).
    void RequestShaderReload() { m_shaderReloadRequested = true; }
    // Any thread: sets the base colour of every material in use named `name`, without a new pipeline (MaterialManager::
    // EditMaterialBaseColor). `done` runs on the material acceptance domain with the number of materials changed.
    void EditMaterialBaseColor(std::string name, DirectX::XMFLOAT3 color, std::function<void(std::size_t)> done);
    // Any thread: renders every material in use named `binding.material` with a compiled material program (MaterialManager::
    // BindMaterialProgram; docs/material/Materials_Program_Bins.md). `done` runs on the material acceptance domain with an
    // error, or an empty string once the binding is queued; the material switches when the program's pipeline is ready.
    void BindMaterialProgram(br::render::MaterialProgramBinding binding, std::function<void(std::string)> done);
    // Any thread (diagnostics): unbinds the content programs of the materials named `name` ("*": all), as their retirement would
    // (MaterialManager::UnbindContentPrograms). `done` runs on the material acceptance domain with the number unbound.
    void UnbindMaterialPrograms(std::string name, std::function<void(std::size_t)> done);
    // Any thread (diagnostics): holds material programs' `time` at `seconds`, or (nullopt) lets it run on from there.
    void HoldMaterialTime(std::optional<double> seconds);
    // Any thread (diagnostics): sets (value) or clears (nullopt) the per-frame dynamic value `slot` (a material.* name without its
    // prefix, or with it) of the materials named `name` (MaterialManager::SetDynamicMaterialValue). `done` runs on the material
    // acceptance domain with the number of materials changed.
    void SetDynamicMaterialValue(std::string name, std::string slot, std::optional<std::array<float, 4>> value, std::function<void(std::size_t)> done);
    // Any thread: sets (value) or clears (nullopt) the per-instance value `slot` ("instance.<n>"; the prefix may be left out) of
    // the objects with these stable scene ids (Components::StableSceneID; MaterialManager::SetInstanceMaterialValue). `done`
    // runs on the material acceptance domain with the number of objects changed.
    void SetInstanceMaterialValue(std::vector<uint64_t> objectIds, std::string slot, std::optional<std::array<float, 4>> value,
        std::function<void(std::size_t)> done);
    // Any thread: opts objects into an overlay source (binding; null: out), composed over their programs' surfaces at run time
    // (BasicRenderer/Assets/MaterialOverlay.h, ORGMaterials/OverlaySources.h). Each object is its stable scene id with the material
    // ids (Material::GetMaterialID) its mesh instances draw: those materials' rows list their primary pixels for the Field
    // compose passes while an object drawing them opts in (no compile, no graph rebuild). `done` runs on the material acceptance domain with the number of objects changed (0
    // when the source is not registered).
    void SetInstanceMaterialOverlay(std::vector<std::pair<uint64_t, std::vector<uint32_t>>> objects,
        std::shared_ptr<const ::org::materials::OverlayBinding> binding, std::function<void(std::size_t)> done);
    // The same as RequestOutputSize (kept for hosts that call it from WM_SIZE).
    void OnResize(UINT newWidth, UINT newHeight) { RequestOutputSize(newWidth, newHeight); }
    void Update(float elapsedSeconds);
    void Render();
    void Cleanup();
    std::shared_ptr<Scene>& GetCurrentScene();
    void SetCurrentScene(std::shared_ptr<Scene> newScene);
    InputManager& GetInputManager();
    bool HandleMenuInput(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    void SetInputMode(InputMode mode);
    void SetCameraSpeed(float speed);
    void SetEnvironment(std::string name);
	bool IsInitialized() const { return m_isInitialized; }
    void SetExternalSceneMode(bool enabled);
    void SetSceneRenderOverlapEnabled(bool enabled);
    void IngestExternalSnapshot(const br::render::SceneFrameSnapshot& snapshot);
    br::render::ObjectStorageStats GetObjectManagerStats() const;
    SamplingReadinessSnapshot GetSamplingReadinessSnapshot(bool includeExpensiveDiagnostics = true) const;
    // Shader pipelines requested and not yet built: on-demand variants (material evaluation, CLod raster), the graph's pass
    // pipelines and the path tracer's program closest hits, queued ones included. A pass or material whose pipeline is pending draws nothing yet.
    uint32_t GetPendingShaderCompileCount() const;
    void SetDeterministicSamplingMode(bool enabled);
    // Callbacks that change the current scene: create, move and destroy entities, set components. Each runs once per
    // Update on the calling thread, before the frame's scene update, at a point where no asynchronous scene update is
    // touching the scene, in registration order. Not called for frames that skip their update, nor in external scene
    // mode. With overlap on, what a hook writes is rendered by the next frame, like camera input.
    br::render::SceneMutationSubscription AddSceneMutationHook(std::function<void(Scene&)> hook,
        br::render::SceneMutationHookOptions options = {});
    // The fly camera: keyboard and mouse moving the primary camera. A script that drives the camera turns it off.
    void SetCameraInputEnabled(bool enabled);
    bool GetCameraInputEnabled() const { return m_cameraInputEnabled; }
    bool GetDeterministicSamplingMode() const { return m_deterministicSamplingMode; }
    br::render::SceneIngestionServices& GetSceneIngestionServices() { return m_sceneIngestionServices; }
    const br::render::SceneIngestionServices& GetSceneIngestionServices() const { return m_sceneIngestionServices; }
    uint64_t GetTotalFramesRendered() const { return m_totalFramesRendered; }
    // Frames whose present has run (M7 step 5). Presents run on the submission thread, so it can trail GetTotalFramesRendered,
    // which counts Render calls, by the frame queued there. Pace by this one: a frame counted here has been handed to the
    // display.
    uint64_t GetPresentedFrames() const { return m_presentShared ? m_presentShared->passed.load(std::memory_order_acquire) : m_totalFramesRendered; }
    org::RenderGraph* GetRenderGraph() { return currentRenderGraph; }
    // The attached graph of a frame epoch (FrameEpochs.h: kVisibilityEpoch's is GetRenderGraph), whose extensions' resources
    // only it names (stochastic lighting's guide is the Shading epoch's). Null between graphs.
    org::RenderGraph* GetFrameEpochRenderGraph(uint32_t frameEpoch);
    // What a steady frame must not do (M8 step 4), counted since the start. Render thread. renderer.revisions reports them as
    // "guards"; the scene benchmark and the settings sweep fail when one rises in a window with no setting change.
    struct FrameGuardCounters {
        uint64_t frames = 0;               // Render calls (GetTotalFramesRendered)
        uint64_t builds = 0;               // frame graph builds started
        uint64_t staleRepreparations = 0;  // staged recordings found stale at their first run and recorded again there
        uint64_t unnamedRerecords = 0;     // kept-copy runs that recorded with no reason named
        uint64_t stallPipelineCalls = 0;   // StallPipeline: shutdown and shader reload only
        uint64_t submissionDrains = 0;     // the renderer's own drains of the submission thread (StallPipeline, a swapchain resize)
        uint64_t deviceWaits = 0;          // device-wide waits off the frame path (DeviceManager::DrainSubmissions, before a WaitIdle)
    };
    FrameGuardCounters GetFrameGuardCounters() const;
    // The path tracer's accumulation, for capturing a reference image. buffer is null unless the current graph path traces
    // with pathTracingAccumulate on. framesSinceRestart counts frames prepared since the last restart, so it can lead the
    // buffer's alpha (the sample count the GPU wrote) by the frames in flight; restarts counts restarts since graph build.
    struct PathTracingAccumulation {
        std::shared_ptr<org::PixelBuffer> buffer; // RGBA32F: rgb the running average, a the sample count
        uint64_t framesSinceRestart = 0;
        uint64_t restarts = 0;
    };
    PathTracingAccumulation GetPathTracingAccumulation() const;
    // The physical camera lens's control commands (lens.get, lens.set, lens.selftest, lens.selftest.status, and lens.flare.get,
    // lens.flare.set, lens.flare.selftest, lens.flare.selftest.status for its ghost flares): a JSON
    // request, a JSON reply. Throws std::exception on a bad request. See SARP's docs/lens_simulation.md.
    std::string HandleLensControl(const std::string& command, const std::string& requestJson);
    // upscaler.get: the upscaling mode requested, the one the current graph runs and what its last evaluation ran, as JSON.
    std::string DescribeUpscaler() const;
    // renderer.revisions: graph builds so far, the last build's reasons, what is pending, and the frame count, as JSON
    // ({"builds", "last_build_frame", "last_build_reasons", "pending", "topology_requests", "frames"}).
    std::string DescribeGraphRevisions() const;
    // renderer.memoryDump: writes the frame graph's VRAM usage dump now (rendergraph_dumps/rendergraph_vram_usage_latest.txt)
    // and logs the frame placement when it is on, so memory can be read after placements settle. Render thread. JSON reply.
    std::string DumpFrameGraphMemory();
    // upscaler.simulate_failure: see UpscalingManager::SimulateFailures.
    void SimulateUpscalerFailures(uint32_t outOfMemoryFrames, uint32_t settingsFailures);
    // Reads the primary view's visibility and visible clusters from one frame, so a tool can say what
    // drew each pixel. done runs on a readback thread. Returns false, without calling it, if the frame
    // has no such resources yet. Each call copies both resources, so this is not for every frame.
    struct CLodInspectionFrame {
        uint64_t frame = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint64_t> visibility;  // width * height keys
        std::vector<std::byte> visibleClusters;
        std::shared_ptr<const std::vector<std::byte>> drawRecords;
        std::shared_ptr<const std::vector<std::byte>> meshMetadata;
        // Filled when available; a pick (Diagnostics/CLodPixelPick.h) uses them to reach a pixel's mesh and material.
        std::shared_ptr<const std::vector<std::byte>> perMeshes;      // PerMeshCB material records (palette rows among them)
        std::shared_ptr<const std::vector<std::byte>> meshTemplates;  // PerMeshInstanceCB rows (CLod's mesh templates)
        std::shared_ptr<const org::clod::CLodClusterPlaces> clusterPlaces; // the part and group of a visible cluster, by its page
        std::vector<std::byte> visibleClusterSideBand;  // uint2 per visible cluster: assembly transform, palette index
        std::vector<std::byte> reyesDiceQueue;          // CLodReyesDiceQueueEntry rows, for patch keys
        std::uint32_t reyesPatchIndexBase = 0xFFFFFFFFu; // key clusters at or above this are dice-queue entries
        std::vector<std::byte> surfaceRecords;          // SARPSurfaceRecordV1 rows (32 bytes), as many as pixels
        // identity.x per pixel (width * height): the record a pixel uses. Pixels of a wave with equal records share one.
        std::vector<std::uint32_t> surfaceRecordIndices;
        // The layout-7 header word per pixel (width * height). Empty when the graph has no header target.
        std::vector<std::uint32_t> slabHeaders;
        std::vector<std::string> missingReadbacks;      // optional readbacks that had not arrived when it was handed over
        bool pathTraced = false;  // read after PathTracePass: surface records only, no visibility or clusters
        // Path traced frames: the primary hits the pixel watch recorded at picked pixels (BR_RT_PIXEL_WATCH_PICK), which
        // stand in for visibility keys there. The watch reads back a frame or two behind the surfaces.
        struct PathTracedHit {
            uint32_t x = 0, y = 0;
            uint32_t drawRecord = 0, assemblyTransform = 0, part = 0, partGroup = 0, localMeshlet = 0, primitive = 0;
            uint32_t materialSlot = 0, paletteBase = 0, materialDataIndex = 0;
        };
        std::vector<PathTracedHit> pathTracedHits;
    };
    // A pending inspection. A readback of a resource its anchor pass does not touch never arrives, so a caller that can
    // live without the optional ones hands over what has arrived.
    class CLodInspectionRequest {
    public:
        virtual ~CLodInspectionRequest() = default;
        // Delivers the frame now when the visibility and clusters arrived. False when they have not, or it already went.
        virtual bool FinishWithAvailable() = 0;
        virtual std::string Missing() const = 0;
    };
    std::shared_ptr<CLodInspectionRequest> StartCLodInspectionFrame(std::function<void(CLodInspectionFrame&&)> done);
    bool RequestCLodInspectionFrame(std::function<void(CLodInspectionFrame&&)> done) { return StartCLodInspectionFrame(std::move(done)) != nullptr; }
    const org::RenderGraph* GetRenderGraph() const { return currentRenderGraph; }
    bool RequestPipelineReplacement(br::pipeline::PipelineRecipe recipe);
    // CLod's transparent geometry on demand (Materials_Cutover.md D141): the recipe gains ClusterLodAlphaTechnique, with the
    // opaque CLod technique's options, the first frame the published scene has a CLod transparent workload. Without it a blended
    // object has no pass that draws it; with it always on, a scene without blended content pays its empty passes (~0.35 ms).
    void SetCLodAlphaOnDemand(bool onDemand) { m_clodAlphaOnDemand = onDemand; }
    void StartAsyncStateGraphTrace(br::render::AsyncStateGraphTraceConfig config = {});
    [[nodiscard]] bool AsyncStateGraphTraceActive() const;
    br::render::AsyncStateGraphTraceReport StopAsyncStateGraphTraceAndWriteReport(
        const std::filesystem::path& outputDirectory);
    void SetProducerPersistentState(std::shared_ptr<ProducerPersistentState> state) {
        if (m_isInitialized) throw std::logic_error("producer persistent state must be set before initialization");
        m_producerPersistentState = state ? std::move(state) : std::make_shared<ProducerPersistentState>();
    }
    const br::pipeline::PipelineRecipe& GetPipelineRecipe() const { return m_pipelineRecipe; }
    void SetPipelineReplacementDebugBreakHandler(std::function<void()> handler) {
        m_pipelineReplacementDebugBreakHandler = std::move(handler);
    }

private:
	bool m_isInitialized = false;
    bool m_deterministicSamplingMode = false;
    HWND m_hwnd = nullptr;
    rhi::Device m_device;

    rhi::SwapchainPtr m_swapChain;

    rhi::DescriptorHeapPtr rtvHeap;
	std::vector<rhi::ResourceHandle> renderTargets;
	std::vector<std::shared_ptr<org::ExternalTextureResource>> m_backbufferResources;
	std::shared_ptr<org::DynamicResource> m_dynamicBackbuffer;
	// The attached graphs' presentation surfaces (the attached ResolutionObjects'), which Update points the dynamic one at and the
	// presentation copy reads.
	std::vector<std::shared_ptr<org::PixelBuffer>> m_presentationColorResources;
	std::shared_ptr<org::DynamicResource> m_dynamicPresentationColor;
    //ComPtr<ID3D12DescriptorHeap> dsvHeap;
	//std::vector<ComPtr<ID3D12Resource>> depthStencilBuffers;
	//Components::DepthMap m_depthMap;
    std::vector<rhi::CommandAllocatorPtr> m_commandAllocators;
    std::vector<rhi::CommandListPtr> m_commandLists;
    UINT rtvDescriptorSize;
    UINT dsvDescriptorSize;
    uint8_t m_frameIndex = 0;
    // Logical-frame preparation advances independently once async queue
    // prefill is enabled. m_frameIndex remains the acquired swapchain image.
    uint8_t m_preparationFrameIndex = 0;
    double m_lastWaitForFrameMs = 0.0; // The frame's WaitForFrame, for the hitch log in FrameMaintenance.
    // The last Present's duration and return time, for the swapchain resize's log (how far ahead of the display the frames are).
    double m_lastPresentMs = 0.0;
    std::chrono::steady_clock::time_point m_lastPresentReturned{};
    // M7 step 5: the frame host submits its epochs on its submission thread, and Render queues the frame's presentation tail,
    // Present and the frame fence's signal behind them as one closure (EnqueuePresent). At most one present is queued ahead of
    // the thread: Render waits for the previous one first. The frame slot advances round robin, apart from the swapchain image,
    // which the closure reads when it presents. A resize at an attach is made in the attach frame's present closure, before its
    // presentation tail, so the wait for the old frames' presents overlaps the render thread's next frame.
    struct PendingSwapchainResize { UINT width = 0, height = 0; };
    std::optional<PendingSwapchainResize> m_pendingSwapchainResize;
    // What the present closures report to the render thread.
    struct PresentShared {
        std::atomic<uint64_t> passed{0};        // closures finished
        std::atomic<bool> modeChanged{false};   // a present reported a mode change
        uint64_t modeChangeGeneration = 0;      // m_swapchainGeneration when that present was queued (written before modeChanged)
        // A resize made in a closure, for the render thread to take up at its next present (written before passed).
        // resizeOccluded: the window was minimized, the swapchain is as it was and the resize is asked for again.
        bool resized = false, resizeFailed = false, resizeOccluded = false;
        UINT resizedWidth = 0, resizedHeight = 0;
        double resizeWaitMs = 0.0, resizeBuffersMs = 0.0;
    };
    std::unique_ptr<PresentShared> m_presentShared;
    uint64_t m_presentsQueued = 0;
    std::chrono::steady_clock::time_point m_lastHiddenFrame{}; // The last frame of a minimized window, which nothing else paces.
    // Whether the window is minimized or has no client area, so that no frame of it can be shown.
    bool WindowShowsNothing() const;
    std::chrono::steady_clock::time_point m_updateBegin{};
    void EnqueuePresent(org::RenderGraph* presentationGraph);
    void HandlePresentModeChange(uint64_t generationAtPresent);
    // The backbuffer views and wrappers for the swapchain's current images at this size (CreateRTVs without the settings).
    void UpdateBackbufferViews(UINT width, UINT height, bool trace);
    // On the submission thread, in an attach frame's present closure: waits for every earlier frame's fence, then resizes the
    // swapchain and updates the backbuffer views. The render thread takes the result at its next present (PresentShared).
    void ResizeSwapChainAtPresent(uint64_t fenceValue, UINT width, UINT height, bool trace);
    // The presentation tail: copies the frame's presentation color into the backbuffer through the graph's external client.
    void SubmitPresentationTail(org::RenderGraph& presentationGraph, const std::shared_ptr<org::PixelBuffer>& presentationSource,
        const std::shared_ptr<org::ExternalTextureResource>& backbuffer);
    // The pass timestamps of the last run the frame host retired, per queue ([0] graphics, [1] compute), for the hitch log
    // and the GPU timeline dump (OnFrameHostRunCompleted). Pass indices into the statistics service's names.
    struct CompletedPassStamp { int passIndex = -1; uint64_t begin = 0, end = 0; double milliseconds = 0.0; };
    std::array<std::vector<CompletedPassStamp>, 2> m_completedPassStamps;
    void OnFrameHostRunCompleted(uint64_t hostFrame, const org::runtime::IStatisticsService& stats);
    uint64_t m_totalFramesRendered = 0;
	uint8_t m_numFramesInFlight = 3;
    rhi::TimelinePtr m_frameFence;
    std::vector<UINT64> m_frameFenceValues; // Store fence values per frame
    UINT64 m_currentFrameFenceValue = 1; // Start at 1, waiting on 0 is meaningless

	rhi::TimelinePtr m_readbackFence;
    rhi::TimelinePtr m_copyReadbackFence;
	rhi::TimelinePtr m_legacyReadbackFence;

    InputManager inputManager;
    MovementState movementState;
    float verticalAngle = 0;
    float horizontalAngle = 0;

    std::shared_ptr<Scene> currentScene;

    // The ORG runtime every graph runs on: created before the first graph, destroyed after the last.
    std::shared_ptr<org::Runtime> m_orgRuntime;
    // GPU mip generation and BC7 compression, in a graph of their own next to the frame graph.
    std::unique_ptr<br::render::TextureJobGraph> m_textureJobs;
    std::unique_ptr<br::render::EnvironmentJobGraph> m_environmentJobs;
    // The frame graphs' host. It builds the graph from extension factories (the renderer's declarations and its pipeline
    // extensions, FrameGraphExtensions.h), and prepares and submits each frame (ExecuteFrame).
    std::unique_ptr<org::GraphHost> m_frameHost;
    // The AMD LPM constants every build shares (FrameBuildInputs::lpmConstants), made by the first build.
    std::shared_ptr<org::Resource> m_lpmConstants;
    // The luminance auto exposure has adapted to (FrameBuildInputs::adaptedLuminance), made by the first build.
    std::shared_ptr<org::Resource> m_adaptedLuminance;
    // The host's epochs: one that holds only the host's upload pass, run on frames the renderer holds back (publication
    // backpressure) so staged uploads still reach the GPU; and the frame's. The frame epochs (FrameEpochs.h) are the
    // host's epoch ids, Visibility, Shading, Post and Overlay, each a graph of its own (M4 step 6). kFrameEpoch is the first.
    static constexpr uint32_t kUploadEpoch = 0;
    static constexpr uint32_t kVisibilityEpoch = br::render::kVisibilityEpoch;
    static constexpr uint32_t kShadingEpoch = br::render::kShadingEpoch;
    static constexpr uint32_t kPostEpoch = br::render::kPostEpoch;
    static constexpr uint32_t kOverlayEpoch = br::render::kOverlayEpoch;
    static constexpr uint32_t kFrameEpoch = kVisibilityEpoch;
    // ORG's frame placement over the frame epochs (GraphHost::SetFramePlacement) is always on. The host proposes layouts; the epochs
    // one changes are built for it and attached together (AdoptFramePlacement). Graphs whose pool placements went stale are rebuilt
    // (ConsolidateFrameGraph).
    // The host's graph. A build replaces it, so it is read again after each attach (FinishFrameBuild).
    org::RenderGraph* currentRenderGraph = nullptr;
    // The extension ids registered on the host, in build order, so a change of extensions removes the old ones. Each id's
    // factory makes what the build in progress decided for it (FrameBuildInputs::extensionMakers): every graph gets its
    // own extension instances, which live and die with it.
    std::vector<std::string> m_frameHostExtensionIds;
    std::vector<std::vector<uint32_t>> m_frameHostExtensionEpochs;  // the host epochs each of m_frameHostExtensionIds is made into
    // The graph IO service: it persists, each graph gets its own extension over it.
    std::shared_ptr<br::render::RenderGraphIOService> m_frameIoService;
    // Set by ExecuteFrameGraph (in Update) once the frame graph was submitted; Render presents that frame.
    bool m_frameExecuted = false;
    uint8_t m_executedPresentationSlot = 0;  // the renderer's slot: presentation color and frame fence
    uint8_t m_executedFrameIndex = 0;        // the swapchain image acquired for it
    bool m_renderGraphRuntimeInitialized = false;
    br::pipeline::PipelineRecipe m_pipelineRecipe;
    std::optional<br::pipeline::PipelineRecipe> m_pendingPipelineRecipe;
    std::optional<br::pipeline::PipelineRecipe> m_pipelineRollbackRecipe;
    mutable std::mutex m_pipelineRecipeMutex;
    bool m_syncingPipelineTopologySettings = false;
    std::function<void()> m_pipelineReplacementDebugBreakHandler;
    // Every request for graph work goes through here (RequestGraphRebuild); Update consumes them at one point per frame.
    br::render::FrameRevisions m_frameRevisions;
    // The build of the attached graph: its inputs (taken on the render thread before the build) and outputs (published after
    // it). See MakeFrameBuild and PublishFrameBuild.
    std::shared_ptr<br::render::FrameBuild> m_frameBuild;
    // The objects the frame's epochs share (FrameBuild.h): made on the render thread, a build takes a copy (MakeFrameBuild).
    std::shared_ptr<br::render::FrameInterface> m_frameInterface;
    // The renderer's transients that several epochs' graphs use, versioned so a frame placement can move them.
    std::shared_ptr<org::services::FrameTransients> m_frameTransients;
    // The last epoch check's crossing set per host epoch's graph, and across them, so a full list is logged only when it
    // changes (CheckFrameEpochInterface, CheckFrameInterfaceAcrossGraphs).
    std::unordered_map<uint32_t, std::string> m_lastFrameEpochCheckKeys;
    std::string m_lastFrameInterfaceCheckKey;
    // Per host epoch: the build its attached graph came from, and how many graphs were attached for it (renderer.revisions).
    std::unordered_map<uint32_t, std::shared_ptr<br::render::FrameBuild>> m_epochBuilds;
    std::map<uint32_t, uint64_t> m_epochGraphBuilds;
    std::vector<uint32_t> m_lastGraphBuildHostEpochs;
    // The frame epoch of each pass of the attached graphs, by name (FrameBuildInputs::knownPassEpochs).
    std::shared_ptr<const std::unordered_map<std::string, uint32_t>> m_knownPassEpochs;
    // The host epochs the attached Visibility graph's build forwarded passes to (ForwardedPasses): built with Visibility.
    uint32_t m_frameForwardMask = 0;
    // The attached build's serial, and whether its epoch check waits for its schedule.
    uint64_t m_frameBuildSerialAttached = 0;
    bool m_frameEpochCheckDeferred = false;
    // Frame-graph builds run on this thread while the attached graph keeps rendering (M3 step 9); the render thread attaches a
    // finished one at its consolidation point (ConsolidateFrameGraph). Null with BASICRENDERER_SYNC_FRAME_BUILD=1: frame graphs
    // then build on the render thread.
    std::unique_ptr<br::render::FrameBuildWorker> m_frameBuildWorker;
    // The next build runs on the render thread: after a GPU idle wait (resize, upscaler restart), the attached graph's
    // resources are gone and it must not render another frame.
    bool m_nextFrameBuildSynchronous = false;
    uint64_t m_frameBuildSerial = 0;
    // Made once: its ECS queries write the world, which a build on another thread must not.
    std::shared_ptr<br::render::DebugSceneSnapshotService> m_debugSceneSnapshots;
    // Made once, for the same reason: CLod's moved shadow casters (FrameBuildInputs), whose query writes the world. One
    // for every build, since it follows each change until the published transforms hold it (BeginFrame).
    std::shared_ptr<br::render::BrCLodInstanceChanges> m_clodInstanceChanges;
    // The resources builds published in the ECS directory, by name (FrameBuild.h, ResourceEntityWrite::directoryKey).
    // Each with the host epoch whose build published it: a build drops only its own epochs' entries it does not publish again.
    struct PublishedResourceEntity {
        std::weak_ptr<org::Resource> resource;
        uint32_t hostEpoch = 0;
    };
    std::unordered_map<std::string, PublishedResourceEntity> m_publishedResourceEntities;
    // The settings the last graph build read (SettingsManager::Snapshot). Opaque here: the type is private to the renderer.
    std::shared_ptr<const SettingsSnapshot> m_graphBuildSettings;
    // What renderer.revisions reports: attached builds, and the last one's frame and reasons.
    uint64_t m_graphBuilds = 0;
    uint64_t m_lastGraphBuildFrame = 0;
    double m_lastGraphBuildMs = 0.0;  // the build itself, on whichever thread ran it, its pipeline waits included
    std::string m_lastGraphBuildReasons;
    struct GraphBuildStatistics {
        uint64_t started = 0;
        uint64_t onRenderThread = 0;   // built on the render thread (the first, synchronous ones)
        uint64_t failed = 0;           // failed or refused at the attach: the old graph kept
        uint64_t discarded = 0;        // dropped before the attach (a GPU idle wait, shutdown)
        uint64_t superseded = 0;       // attached while newer requests waited (a follow-up build answers them)
        uint64_t stagedSets = 0;       // builds of several host epochs attached as one staged set
        uint64_t refusedSets = 0;      // staged sets refused at the attach: every graph of the set dropped
        uint64_t epochFailures = 0;    // GraphHost::PollEpochFailures
        uint64_t inFlightSinceFrame = 0;
        double lastPrepareMs = 0.0;    // render thread: the inputs before the build
        double lastAttachMs = 0.0;     // render thread: the attach and the publication
        double lastPipelineWaitMs = 0.0;
        double lastLatencyMs = 0.0;    // from the build's start to its attach
        double maxRenderThreadMs = 0.0;  // the most render-thread time one build took (prepare + attach; all of it when built there)
        uint64_t lastPipelinesDeclared = 0;
        uint64_t lastFrames = 0;       // frames rendered while the last build ran
        std::string lastError;
        std::string lastEpochFailure;
    } m_graphBuildStats;
    // A request names the host epochs to rebuild (br::render::HostEpochBit; all by default).
    void RequestGraphRebuild(std::string_view reason, uint32_t hostEpochMask = br::render::FrameRevisions::kAllEpochs) {
        m_frameRevisions.RequestTopology(reason, hostEpochMask);
    }
    bool m_shaderReloadRequested = false;

    RenderContext m_context;
    // Most recently accepted immutable logical-frame publication. The render
    // half of the frame never exposes a pointer to mutable m_context.
    std::shared_ptr<const br::render::RendererFrameInputs> m_frameInputs;
    std::uint64_t m_lightArtifactRevision = 1;
    std::uint64_t m_lastLightSourceRevision = 0;
    bool m_lightTablesUploaded = false; // the last light tables posted had their buffers
    std::uint64_t m_lastLightViewFamilyRevision = 0;
    std::uint64_t m_lastPoseSourceRevision = 0;
    std::uint64_t m_poseStateRevision = 0;  // of the last pose state posted: its source's, plus the states that failed to build
    std::uint64_t m_failedPoseStates = 0;
    MaterialEvaluationBuildInputs m_materialEvaluationInputs;
    // Persistent producer state survives graph rebuilds and full/producer
    // recipe switches. It is released only with the renderer/device lifetime.
    std::shared_ptr<ProducerPersistentState> m_producerPersistentState = std::make_shared<ProducerPersistentState>();

	std::string m_environmentName;
	std::unique_ptr<Environment> m_currentEnvironment;
    std::shared_ptr<org::PixelBuffer> m_defaultEnvironmentCubemap = nullptr;
    std::shared_ptr<org::PixelBuffer> m_defaultEnvironmentPrefilteredCubemap = nullptr;
    std::shared_ptr<org::PixelBuffer> m_blueNoiseTexture = nullptr;
    std::shared_ptr<org::PixelBuffer> m_brdfLut;
    // The materials module (ORGMaterials/MaterialsModule.h): its extension makes the surfaces and the lookup tables every frame
    // graph reads (CreateBrMaterialsModule). Made with the global resources, after the texture factory.
    std::shared_ptr<::org::materials::Module> m_materialsModule;
    bool m_warnedUsingFallbackEnvironment = false;
    bool m_warnedNullScene = false;
    bool m_warnedMissingPrimaryCamera = false;

    // GPU resource managers
    std::unique_ptr<LightManager> m_pLightManager;
    std::unique_ptr<MeshManager> m_pMeshManager;
    std::unique_ptr<ObjectManager> m_pObjectManager;
    std::unique_ptr<IndirectCommandBufferManager> m_pIndirectCommandBufferManager;
    std::unique_ptr<ViewManager> m_pViewManager;
    br::render::DepthHistoryPublicationService m_depthHistory;
	std::unique_ptr<EnvironmentManager> m_pEnvironmentManager;
	br::render::EnvironmentWorkServices m_environmentWorkServices;
	uint64_t ComputeEnvironmentRevision() const; // UpdateContext::environmentRevision
    std::unique_ptr<MaterialManager> m_pMaterialManager;
	std::shared_ptr<SkeletonManager> m_pSkeletonManager = nullptr;
    std::unique_ptr<TerrainManager> m_pTerrainManager;
    std::unique_ptr<br::ReadbackManager> m_pReadbackManager;
    // Diagnostic and telemetry captures (br::GetReadbackCaptureService). ORG has no capture service any more.
    std::shared_ptr<br::FrameReadbackCaptures> m_readbackCaptures;
    std::unique_ptr<TextureFactory> m_pTextureFactory;
    std::shared_ptr<org::clod::ICLodRayTracingSystem> m_clodRayTracingSystem = nullptr;
    // 0 raster, 1 raytraced, 2 raster with agreement against rays counted. See "rayTracedPrimaryVisibilityMode".
    uint32_t m_rayTracedPrimaryVisibilityMode = 0u;
    bool m_rayTracedShadows = false;
    // Stochastic lighting is asked for: its technique and the shadow map's are in a raster recipe, on a device that can trace
    // clusters. It runs (ShadowingMode::StochasticRayTraced) once the BVH it traces exists too. RendererGraphConstruction.cpp.
    bool StochasticLightingRequested() const;
    bool StochasticLightingActive() const;
    // Shadows are on and the virtual shadow map is built for them: stochastic lighting, when it runs, shadows every light
    // itself, the sun included, and no shadow map pass runs. Published as the "virtualShadowMapsActive" setting at graph
    // build for passes that declare the shadow map's resources.
    bool VirtualShadowMapsActive() const;
    // The renderer's versioned-buffer retirement clock and pools (advanced by frame-slot and graph retirement).
    std::shared_ptr<br::render::VersionedBufferRuntime> m_versionedBuffers;
    std::unique_ptr<br::render::AsyncStateGraph> m_asyncStateGraph;
    std::optional<br::render::AsyncStateGraphTraceConfig> m_pendingAsyncStateGraphTrace;
    std::unique_ptr<br::render::RendererStatePublisher> m_rendererStatePublisher;
    std::unique_ptr<br::render::RendererStateRequestService> m_rendererStateRequests;
    // The modules' publication service (IModulePublicationService) over the state graph; acknowledged at each commit.
    std::shared_ptr<br::render::BrModulePublicationService> m_modulePublications;
    std::array<std::unique_ptr<br::render::VersionedBufferFamily>, br::render::LightTableFamilyCount> m_lightTableFamilies;
    std::array<std::unique_ptr<br::render::VersionedBufferFamily>, 4> m_poseTableFamilies;
    std::unique_ptr<br::render::StateBuildRetry> m_lightTableRetry;
    std::unique_ptr<br::render::StateBuildRetry> m_poseStateRetry;
    TaskScope m_rendererStateCommitScope;
    TaskScope m_presentationTailScope;
    ShaderVariantRequestService m_shaderVariantRequestService;

    br::render::SceneIngestionServices m_sceneIngestionServices;
    // What departed scene objects still hold in the managers below, until no frame can read it (ReleaseRetiredSceneResources).
    std::shared_ptr<br::render::SceneRetirementQueue> m_sceneRetirements;
    br::render::PoseInstanceRegistrationService m_poseInstanceRegistrationService;
    br::render::SceneRenderableResidencyService m_sceneRenderableResidencyService;
    br::render::SceneAssetRequestService m_sceneAssetRequestService;
	br::render::StaticWorkloadRequestService m_staticWorkloadRequestService;
	br::render::StaticObjectRequestService m_staticObjectRequestService;
	br::render::StaticGeometryRequestService m_staticGeometryRequestService;
	br::render::StaticMaterialRequestService m_staticMaterialRequestService;
    FrameTimer m_frameTimer;

    void LoadPipeline(HWND hwnd, UINT x_res, UINT y_res);
    // The core colour targets and the presentation surfaces, for the render and output sizes of the upscaler configuration the
    // next build captures (M5 step 4: never the live settings, so the build and these agree). New objects every call: the attached
    // graphs keep theirs (M5 step 5). The core provider (which builds snapshot) takes them at once.
    std::shared_ptr<br::render::ResolutionObjects> CreateTextures(DirectX::XMUINT2 renderResolution, DirectX::XMUINT2 outputResolution);
    // The objects the next build registers (the newest size's), and the attached graphs' (current from their build's attach).
    std::shared_ptr<br::render::ResolutionObjects> m_buildResolutionObjects;
    std::shared_ptr<br::render::ResolutionObjects> m_attachedResolutionObjects;
    // At an attach whose build was made for other objects than the attached ones: the swapchain (when the output size changed),
    // the presentation surfaces, the primary view's depth maps and the resolution settings switch to them (PublishFrameBuild).
    void SwitchResolutionObjects(const std::shared_ptr<br::render::ResolutionObjects>& objects);
    // The render and output sizes the next build is made for: the latest upscaler configuration's.
    struct FrameResolution {
        DirectX::XMUINT2 render{};
        DirectX::XMUINT2 output{};
    };
    FrameResolution BuildResolution() const;
    // The sizes the attached graphs were built for (PublishFrameBuild), which per-frame values follow; the build's sizes before
    // the first attach.
    FrameResolution AttachedResolution() const;
    std::optional<FrameResolution> m_attachedResolution;
    // The light grid the attached Shading graph's buffers hold: its settings (tile size, slices) at the attached render size.
    LightGridShape AttachedLightGrid() const;
    std::optional<DirectX::XMUINT2> m_attachedLightGridSettings;
    // The resolution revision's consumption, for renderer.revisions (M5 step 4).
    struct ResolutionStatistics {
        uint64_t consumed = 0;          // consolidation points that took a request
        uint64_t applied = 0;           // of those, the ones that changed a size or the upscaler configuration
        uint64_t unchanged = 0;         // the ones that asked for what was there (nothing built)
        uint64_t deferredFrames = 0;    // frames a request waited for a build in flight
        uint64_t settleFrames = 0;      // frames a window size waited for the size to settle (M5 step 6)
        uint64_t swapchainResizes = 0;
        uint64_t swapchainOnlyResizes = 0;   // a present's mode change at the same size: the swapchain made again, nothing built
        uint64_t staleModeChanges = 0;       // mode changes a swapchain made since then answered (dropped)
        uint64_t resolutionBuilds = 0;  // builds started for an applied request
        uint64_t resolutionBuildsInFlight = 0;
        uint64_t maxResolutionBuildsInFlight = 0;
        uint32_t maxCoalesced = 0;      // the most requests one consumption answered
        uint32_t lastCoalesced = 0;
        uint64_t lastFrame = 0;
        double lastApplyMs = 0.0;       // render thread: the swapchain, the configuration, the textures and the depth resync
        double maxApplyMs = 0.0;
        double lastPrepareMs = 0.0;     // of that, UpscalingManager::Prepare (its render-size query)
        double maxPrepareMs = 0.0;
        // At the attach (M5 step 5): the switch to a build's ResolutionObjects, and of it the wait for the frames that used the
        // backbuffers and ResizeBuffersAfterFrames itself.
        uint64_t switches = 0;
        double lastSwitchMs = 0.0;
        double maxSwitchMs = 0.0;
        double lastSwapchainWaitMs = 0.0;
        double maxSwapchainWaitMs = 0.0;
        double lastResizeBuffersMs = 0.0;
        double maxResizeBuffersMs = 0.0;
        // Every StallPipeline (a device idle wait): shutdown and shader reload only, since M5 step 5.
        uint64_t stallPipelineCalls = 0;
        std::string lastStallReason;
        std::string lastReasons;
    } m_resolutionStats;
    // A request was applied and the build that answers it has not started yet.
    bool m_resolutionBuildRequested = false;
    // Counts the swapchain's (re)creations (ResizeSwapChain), and the count when a present last reported a mode change: a mode
    // change reported by a swapchain made again since is answered already (M5 step 8).
    uint64_t m_swapchainGeneration = 0;
    uint64_t m_modeChangeSwapchainGeneration = 0;
	void TagDLSSResources(ID3D12Resource* pDepthTexture);
    void MoveForward();
    void SetupInputHandlers();
    void CreateGlobalResources();
    void CreateDefaultEnvironmentResources();
    // The BRDF integration LUT, rendered on first use by a one-shot job graph.
    std::shared_ptr<org::PixelBuffer> EnsureBrdfLut();
    // The consolidation point's graph work (Update): attaches a finished build, then starts one for the requests made so far
    // if none is running. A build runs on m_frameBuildWorker, or on the render thread when it must (the first one, after a
    // GPU idle wait, BASICRENDERER_SYNC_FRAME_BUILD=1).
    void ConsolidateFrameGraph();
    // Starts a build for the requests made so far unless one runs, on the build thread or (when it must) here.
    void StartAndRunFrameBuild();
    // Render thread: the build's inputs, the host's extensions. Null when the build cannot start yet (its requests are put
    // back).
    std::shared_ptr<br::render::FrameBuildJob> StartFrameBuild(br::render::FrameRevisions::Pending requests);
    // Any thread: the build itself (GraphHost::BuildEpochGraph) and its own pipelines' wait.
    void RunFrameBuild(br::render::FrameBuildJob& job);
    // Render thread: attaches a finished build and publishes it, or keeps the old graph if it failed.
    void FinishFrameBuild(std::shared_ptr<br::render::FrameBuildJob> job);
    // Render thread: waits for the build in flight and drops it; its requests are asked again.
    void DiscardFrameBuildInFlight(std::string_view why);
    bool FrameBuildInFlight() const;
    void ApplyPendingPipelineReplacement();
    // Render thread, before a graph build: what the build reads (M3, docs/frame_graph_composition_plan.md).
    void MakeFrameBuild(br::render::FrameBuild& build, flecs::entity primaryCamera);
    // Render thread: what a build's passes declare from at Setup (FrameBuildInputs::lastUpdate).
    std::shared_ptr<const UpdateContext> MakeBuildUpdateContext(const br::render::FrameBuildInputs& in);
    // The last accepted frame's update values, for MakeBuildUpdateContext (m_frameInputs is cleared when a frame starts).
    std::shared_ptr<const UpdateContext> m_lastFrameUpdate;
    // Its render values, with which a build's staged recordings stand in for the first frames after its attach (M6 step 6).
    std::shared_ptr<const RenderContext> m_lastFrameRender;
    // Render thread, after a successful build: hands its outputs to the renderer.
    void PublishFrameBuild(br::render::FrameBuild& build);
    // Render thread: makes the ECS writes a build recorded, in order (FrameBuildOutputs::resourceEntityWrites of each epoch).
    void PublishResourceEntityWrites(br::render::FrameBuild& build);
    // Render thread, from MakeFrameBuild: makes the cross-epoch objects the recipe needs, or again when their shape changed.
    void UpdateFrameInterface(uint64_t primaryViewID);
    void EnsureShadingInputs(bool rayTracedSunShadow, bool stochasticLighting);
    // CLod's late list, for builds that draw blended geometry (FrameInterface::lateClusters).
    void EnsureLateClusters();
    // The building thread, after a build: every pass has a frame epoch (an error names those that have none), and what
    // crosses epochs is logged. Nullopt while the graph has no schedule yet (a graph built in place, before its first frame).
    // hostEpoch: the host epoch the graph is built for (kNoFrameEpoch: a graph with no epoch filter).
    std::optional<std::string> CheckFrameEpochInterface(org::RenderGraph& graph, const br::render::FrameBuild& build, uint64_t serial,
        uint32_t hostEpoch);
    // Render thread, after an attach: what the attached host epochs' graphs share, by identity, and names that are separate
    // objects in two graphs (M4 step 5).
    void CheckFrameInterfaceAcrossGraphs(uint64_t serial);
    // Each graph's schedule trace, taken by CheckFrameEpochInterface on the thread that built it, for the across-graphs check at
    // the attach (a trace of every graph there cost about 1.2 ms of render thread per attach). Kept for the attached graphs only.
    std::mutex m_graphTraceMutex;
    std::unordered_map<const org::RenderGraph*, std::shared_ptr<const org::ScheduleTrace>> m_graphTraces;
    // The frame host epochs (FrameBuild.h: {1, 2, 3, 4}), each a graph of the host.
    std::vector<uint32_t> FrameGraphHostEpochs() const;
    // A host epoch's graph, null before its build.
    org::RenderGraph* FrameGraph(uint32_t hostEpoch);
    // The graph that presents: the last host epoch's (Overlay's, with PresentationReadyPass).
    org::RenderGraph* PresentationGraph();
    // The host epochs a recipe replacement changes (a FrameRevisions mask).
    static uint32_t RecipeChangeHostEpochs(const br::pipeline::PipelineRecipe& before, const br::pipeline::PipelineRecipe& after);
    // The host epochs a build of these requests builds (StartFrameBuild). shadowVariant: the build makes the CLod shadow variant
    // (its extension makers, known once MakeFrameBuild ran), whose Visibility graph needs a Shading graph built with it.
    std::vector<uint32_t> SelectBuildHostEpochs(uint32_t topologyEpochs, bool shadowVariant);
    // A bool setting that is a technique of the pipeline recipe, or an option of one (enableGTAO, enableShadows, ...).
    struct RecipeSetting {
        const char* name;
        // A path-traced recipe has it too. Otherwise it describes the raster recipe only: while path tracing it keeps the value
        // raster will have when it is back.
        bool pathTraced;
        bool (*read)(const br::pipeline::PipelineRecipe&);
        void (*write)(br::pipeline::PipelineRecipe&, bool);
    };
    static std::span<const RecipeSetting> RecipeSettings();
    void OnRecipeSettingChanged(const RecipeSetting& setting, bool value);
    // Writes the value into every recipe it describes: the next build's, and the raster recipe kept while path tracing. False,
    // with the reasons, when one would not be valid; then none changes.
    bool WriteRecipeSetting(const RecipeSetting& setting, bool value, std::vector<std::string>& errors);
    // Writes the recipe-backed settings from m_pipelineRecipe.
    void SyncPipelineTopologySettings();
    // Gives a build's settings the values of the recipe it is made from. A setting written since then asks for a recipe that waits for
    // the next build, and passes that read the new value would declare resources this build does not make.
    static void TakeRecipeSettings(SettingsSnapshot& settings, const br::pipeline::PipelineRecipe& recipe);
    // After the recipe changed without the user's asking: the path tracing setting and its upscaler follow it.
    void SyncPathTracingMode();
    br::pipeline::PipelineRecipe GetPipelineRecipeForMutation() const;
    // Render thread, before the settings snapshot: makes the BVH when anything traces it (it decides
    // StochasticLightingActive). Whether ray tracing is ready for the build.
    bool PrepareFrameRayTracing();
    // Render thread, from MakeFrameBuild: the build's extensions, in build order, and what each makes (which CLod variants
    // and their options, stochastic lighting's options, the recipe's extensions, the caster set and the VSM atlas).
    void MakeFrameExtensions(br::render::FrameBuild& build);
    // Registers the declarations and the build's extension ids on the host, in build order, unless they already are.
    void RegisterFrameHostExtensions(const std::vector<std::string>& extensionIds,
        const std::unordered_map<std::string, uint32_t>& extensionEpochs);
    // The renderer's part of a graph build, run by the host (DeclarationGraphExtension): first its providers, last its passes.
    void DeclareFrameProviders(org::RenderGraph& graph);
    // The renderer's passes, in recipe order. Each technique's are declared by its frame epoch's function and tagged with it.
    void DeclareFramePasses(org::RenderGraph& graph);
    void DeclareVisibilityPasses(const br::render::FramePassDeclaration& declaration, br::pipeline::TechniqueId id);
    void DeclareShadingPasses(const br::render::FramePassDeclaration& declaration, br::pipeline::TechniqueId id);
    void DeclarePostPasses(const br::render::FramePassDeclaration& declaration, br::pipeline::TechniqueId id);
    void DeclareOverlayPasses(const br::render::FramePassDeclaration& declaration, br::pipeline::TechniqueId id);
    // Submits the frame graph for this frame: everything Render did before the graph's execution, then ExecuteFrame.
    void ExecuteFrameGraph(const org::UpdateExecutionContext& context);
    // The render thread's ExecuteFrame time per host epoch and per frame, logged as means every 600 frames.
    void RecordFrameGraphExecution(size_t index, double milliseconds, double waitMs = 0.0, double updateMs = 0.0, double executeMs = 0.0);
    struct FrameGraphExecutionTiming {
        std::vector<double> epochMs;
        double waitMs = 0.0, updateMs = 0.0, executeMs = 0.0;  // GraphHost::LastFrameTimings, summed over epochs
        double totalMs = 0.0;
        double worstMs = 0.0;
        uint32_t frames = 0;
        // This frame's, for the slow-frame line: each epoch's time and phases, and the consolidation point's time before it.
        std::string frameEpochs;
        double consolidationMs = 0.0;
        // Per host epoch (M6 step 2): the render thread's time by stage, summed over the frames (GraphHost::LastFrameTimings).
        static constexpr size_t kStages = 14;
        std::vector<std::array<double, kStages>> stageMs;
        // Per host epoch (M6 step 3): what its runs did with their kept copies (GraphHost::SetKeptEpochs), and why the ones that
        // recorded did (GraphHost::TakeKeptStats).
        struct Kept {
            uint64_t runs = 0, reused = 0, kept = 0, unkeepable = 0;
            std::map<std::string, uint64_t> reasons;
            // The revision audit (M6 step 4, BASICRENDERER_KEPT_RECORDING_AUDIT): reused runs audited, passes compared, passes
            // that cannot be compared, and the passes whose frame data differed while their revision was the same, by name.
            uint64_t audited = 0, auditCompared = 0, auditUncomparable = 0, auditMismatches = 0;
            std::map<std::string, uint64_t> mismatches;
            // Staged recordings (M6 step 6) at their first use: submitted, or recorded again ("staged: ..." reasons).
            uint64_t stagedReused = 0, stagedRecorded = 0;
            // Batch reuse (M6 step 7, GraphHost::SetKeptBatchReuse): runs that submitted some batches of the kept recording and
            // recorded the rest, the batches submitted again and recorded, and why the recorded ones recorded.
            uint64_t partial = 0, batchesReused = 0, batchesRecorded = 0;
            std::map<std::string, uint64_t> batchReasons;
        };
        std::vector<Kept> kept;
        // With the submission thread (M7 step 5): each host epoch's execution on the thread by stage (retire, admission, acquire,
        // record, submit, commit, the rest, the completion points), from GraphHost::TakeSubmittedExecutions, and its runs.
        static constexpr size_t kThreadStages = 8;
        std::vector<std::array<double, kThreadStages>> threadStageMs;
        std::vector<uint64_t> threadRuns;
        uint64_t threadFailed = 0;
        // The render thread's whole frame, from Update's start to Render's end, and the waits in it: WaitForFrame, Present on
        // the render thread (without the submission thread), and the present lead's wait for the previous present closure.
        double renderThreadFrameMs = 0.0, waitForFrameMs = 0.0, inlinePresentMs = 0.0, presentLeadWaitMs = 0.0;
        uint32_t renderThreadFrames = 0, presentLeadWaits = 0;
    } m_frameGraphExecutionTiming;
    // Takes what the submission thread did with the frame's executions (GraphHost::TakeSubmittedExecutions) into the timing.
    void RecordSubmittedExecutions();
    // The frame's close (RecordFrameGraphExecution with SIZE_MAX): its totals, the slow-frame lines and every 600 frames the means.
    void FinishFrameGraphExecution(double milliseconds);
    // Adds an epoch's kept-recording statistics (GraphHost::TakeKeptStats) to the timing and the totals.
    void AddKeptStats(size_t index, uint32_t host);
    // The same since the start, by host epoch, for renderer.revisions' "recordings".
    std::map<uint32_t, FrameGraphExecutionTiming::Kept> m_keptRecordingTotals;
    // FrameGuardCounters' own counts: kept-copy runs that recorded with no reason (AddKeptStats) and the renderer's drains.
    uint64_t m_unnamedRerecords = 0;
    uint64_t m_submissionDrains = 0;
    // Frames since the latest attach of frame graphs (FinishFrameBuild), for the first frames' line. UINT32_MAX: none yet.
    uint32_t m_framesSinceFrameGraphAttach = UINT32_MAX;
    // The frame placement version at the last frame's end, and the frames logged since it changed (diagnostic, M5 step 7).
    uint64_t m_lastFramePlacementId = 0;
    uint32_t m_framesSinceFramePlacementChange = UINT32_MAX;
    // The frame placement the next build, or the one in flight, is for (GraphHost::BuildForPlacement), and the epochs it changes:
    // every build started meanwhile includes them, so their graphs attach as one set, which adopts it. Null: none.
    std::shared_ptr<const org::FramePlacementVersion> m_buildPlacement;
    uint32_t m_buildPlacementMask = 0;
    // The PlacementHash of a proposal whose build failed: the same layout is not tried again. 0: none.
    uint64_t m_refusedPlacementHash = 0;
    // Video memory is nearly used up (FollowVideoMemory); the frame placement then closes its gaps sooner.
    bool m_videoMemoryShort = false;
    // Gives the allocator's empty blocks back, over the target and after a peak (FollowVideoMemory).
    org::services::memory::BlockTrim m_blockTrim{ br::VideoMemoryTarget() };
    // The consolidation point, with nothing else to build: takes the host's proposed frame placement, if there is one, and
    // requests the build that adopts it.
    void AdoptFramePlacement();
    // Gives the pending placement up: the epochs stay on, or are built for, the layout the host runs. refused: do not try it again.
    void DropFramePlacement(std::string_view why, bool refused);
    void FollowVideoMemory();
    // No mixed frames (M4 step 7): each frame, before its first ExecuteFrame, every host epoch's attached graph (GraphHost::
    // BuildGeneration) is mapped back to the build that attached it. A frame is mixed when an epoch runs an older build than
    // another epoch's build attached together with it (a build's set must run whole). Counted per 600 frames and in total.
    struct FrameSetCheck {
        // Per host epoch: the build serial of each ORG build generation the renderer attached (the latest few).
        std::unordered_map<uint32_t, std::map<uint64_t, uint64_t>> serialOfGeneration;
        // Per build serial: the host epochs it attached together.
        std::map<uint64_t, std::vector<uint32_t>> setOf;
        uint64_t frames = 0, mixed = 0, unknown = 0;            // since the last log line
        uint64_t totalFrames = 0, totalMixed = 0, totalUnknown = 0;
    } m_frameSetCheck;
    // Records the host epochs a build attached together (FinishFrameBuild).
    void RecordAttachedBuildSet(uint64_t serial, const std::vector<uint32_t>& hosts);
    // Checks the frame about to execute; false for a mixed frame (logged).
    bool CheckFrameBuildSet();
    // A frame the renderer holds back still submits the uploads producers staged (the upload epoch).
    void SubmitUploadsWithoutFrame();
    void HandlePipelineReplacementFailure(const std::exception& error);
    // After a graph built with the current recipe: drops what only a failed replacement could have needed.
    void ConfirmPipelineReplacement();
    void SetSettings();
    void SetEnvironmentInternal(std::wstring name);
    bool IsSceneReadyForFrame(bool logWarnings = true);
    flecs::entity GetValidatedPrimaryRenderCamera(bool attemptResync = true);
    void BootstrapCommittedSceneSnapshot();
    void CommitCompletedSceneSnapshot();
    void ScheduleSceneUpdateTask(float elapsedSeconds);
    bool HasCommittedSceneSnapshot() const;
    bool NeedsSceneSnapshotBootstrap() const;
    br::render::SceneOverlapStatus GetSceneOverlapStatus() const;
    void WaitForFrame(uint8_t frameIndex);
    void SignalFence(rhi::Queue commandQueue, uint8_t currentFrameIndex);
    void AdvanceFrameIndex();
    void CheckDebugMessages();
    void CreateRTVs();
    void RunAnimationUpdateStage(float elapsedSeconds);
    void RunTransformPropagationStage();
    void RunSceneBridgeSyncStage();
    void RegisterExternalSnapshotMeshes(const br::render::SceneFrameSnapshot& snapshot);
    void ClearExternalSnapshotMeshRegistrations();
    void ApplyPrimaryCameraInput(float elapsedSeconds);
    void ApplyPrimaryCameraInputToRenderBridge(float elapsedSeconds);
    // Ends the asynchronous scene update's pending work: waits for the task and ingests the snapshot it exported.
    void SettleSceneOverlapState();
    void RunRenderResourceSyncStage();
    void FlushPendingSceneExplorerEdits();
    void RunSceneMutationHooks();
    void WaitForSceneUpdateTask();
    // The draw-set sequence the published state's culling reads, nullopt while no draw set is published.
    std::optional<std::uint64_t> PublishedDrawSetSequence() const;
    // Once per frame, after the scene's changes are ingested (SceneRetirementQueue).
    void ReleaseRetiredSceneResources();
    void QueueSceneNodePositionEdit(uint64_t stableSceneID, DirectX::XMFLOAT3 position);
    void QueueSceneNodeUniformScaleEdit(uint64_t stableSceneID, float uniformScale);
    void BeginFrameTaskGraphCapture();
    void RecordFrameTaskStage(
        const char* stageName,
        br::telemetry::CpuTaskDomain domain,
        const std::chrono::steady_clock::time_point& stageStart,
        const std::chrono::steady_clock::time_point& stageEnd);
    void PublishFrameTaskGraphCapture();
    void MaybeRequestCLodVisibilityTelemetry();
    void MaybeRequestCLodVirtualShadowTelemetry();
    void MaybeRequestCLodVirtualShadowFrameTelemetry();
    void MaybeRequestTerrainRvtTelemetry();
    void ApplyWindowResolutionPreset(WindowResolutionPreset preset);
    // Asks for the upscaler configuration again when UpscalingManager asks: a Ray Reconstruction retry.
    void ReconfigureUpscalerIfRequested();
    // The consolidation point's resolution step (M5 step 4): consumes the resolution revision once a frame, unless a build is in
    // flight. Prepares the upscaler configuration the latest window size and the settings ask for (M5 step 3), makes the objects
    // of its sizes and starts the build for them, unless the latest configuration fits. Nothing the attached graphs use changes:
    // the swapchain and the rest switch at that build's attach (M5 step 5).
    void ApplyResolutionRequest();
    // The swapchain part of a resize, at the attach of the graphs built for the new size: waits for the frames that used the
    // backbuffers (their fences; not the device), ResizeBuffersAfterFrames, outputResolution, the frame slots and the backbuffer
    // views. False when the swapchain could not be resized.
    bool ResizeSwapChain(UINT newWidth, UINT newHeight);
    // Whether the recipe the next build is made from writes Ray Reconstruction's guides.
    bool RayReconstructionGuidesForNextBuild() const;

    // Waits for every frame slot and for the device to go idle. Its only callers are shutdown (Cleanup, twice) and shader reload
    // (M5 step 5; M8 step 3 audit). Shader reload keeps it until kept and staged recordings hold pipeline generations (D6,
    // deferred). Anything else is a regression: FrameGuardCounters::stallPipelineCalls fails a steady window.
    void StallPipeline(std::string_view reason);

	void RunBeforeNextFrame(std::function<void()> fn) {
		m_preFrameDeferredFunctions.defer(fn);
	}

    // Feature support
	bool m_dlssSupported = false;

	// Settings
	bool m_allowTearing = false;
	bool m_clusteredLighting = true;
    bool m_imageBasedLighting = true;
	bool m_gtaoEnabled = true;
	bool m_occlusionCulling = true;
    bool m_bloom = false;
    bool m_clodAlphaOnDemand = false; // SetCLodAlphaOnDemand
    bool m_jitter = true;
	bool m_screenSpaceReflections = false;
    bool m_rayTracedReflections = false;
    bool m_rayTracedSubsurface = true; // OP10.7: enableRayTracedSubsurface
    bool m_rayTracedSubsurfaceForced = false; // OP10.7: BR_RT_SUBSURFACE=1, the BVH for the subsurface pass alone
    // Whether the attached graph has the light grid; before the first attach, whether the recipe asks for one. The frames' shading
    // variants follow it: a frame drawn with the old graph while a build switches clustered lighting has only that graph's resources.
    bool AttachedClusteredLighting() const { return m_lightGridAttached.value_or(m_clusteredLighting); }
    std::optional<bool> m_lightGridAttached; // set at the graph's publication
    bool m_rayTracedSubsurfaceAttached = false; // The attached graph has the subsurface passes (PerFrameCB::subsurfaceRayTraced); set at its publication.
    bool m_screenSpaceSubsurface = true; // OP10.8: enableScreenSpaceSubsurface (where the ray traced pass is not built; BR_SS_SUBSURFACE=0 off)
    bool m_pathTracing = false;
    std::shared_ptr<PathTraceState> m_pathTraceState; // The current graph's, when it path traces.
    std::shared_ptr<br::lens::LensManager> m_lensManager; // The path tracer's physical lens.
    std::shared_ptr<br::lens::GhostFlareManager> m_ghostFlareManager; // The lens's ghost flares.
    // What switching path tracing off goes back to. A successful replacement clears the rollback copy, so it can't serve.
    std::optional<br::pipeline::PipelineRecipe> m_rasterRecipeBeforePathTracing;
    // The upscaler raster used, for when path tracing (which selects DLSS Ray Reconstruction) is switched off.
    std::optional<UpscalingMode> m_upscalingModeBeforePathTracing;
    // Path tracing denoises one sample per pixel with DLSS Ray Reconstruction (falling back to DLSS SR without it), unless
    // it's accumulating; leaving it restores the upscaler from before.
    void SelectPathTracingUpscaler(bool pathTracing);
    bool m_warnedRayTracedReflectionsUnsupported = false;

    std::function<uint16_t()> getShadowResolution;
	std::function<void(float)> setCameraSpeed;
	std::function<float()> getCameraSpeed;
	std::function<void(bool)> setShadowsEnabled;
	std::function<bool()> getShadowsEnabled;
    std::function<uint16_t()> getSkyboxResolution;
	std::function<void(bool)> setImageBasedLightingEnabled;
	std::function<void(std::string)> setEnvironment;
	std::function<uint8_t()> getNumFramesInFlight;
    std::function<bool()> getDrawBoundingSpheres;
	std::function<bool()> getImageBasedLightingEnabled;

    std::vector<br::extensions::SettingSubscription> m_settingsSubscriptions;

    uint64_t m_lastTerrainRvtTelemetryRequestFrame = UINT64_MAX;
    bool m_terrainRvtStatsReadbackPending = false;
    bool m_terrainRvtCountersReadbackPending = false;
    bool m_loggedTerrainRvtTelemetryEnabled = false;

    // Work that must wait for the frame's safe point: a setting written again from inside its own observer (enablePathTracing),
    // the window resolution preset, the environment switch, RunBeforeNextFrame. Graph work is a revision request instead
    // (m_frameRevisions), never a closure here.
    DeferredFunctions m_preFrameDeferredFunctions;
    int32_t m_lastFrameTaskNodeIndex = -1;
    br::render::SceneRenderBridge m_sceneRenderBridge;
    br::render::SceneSourceStateStore m_sceneSourceStateStore;
    br::render::SceneEntityMaterializationService m_sceneEntityMaterializationService;
    bool m_sceneRenderOverlapEnabled = true;
    bool m_externalSceneMode = false;
    bool m_swapChainReady = true;
    bool m_loggedSwapChainNotReady = false;

    // Cached renderer ECS queries for RunRenderResourceSyncStage
    flecs::query<Components::Matrix, Components::RenderableObject, Components::ObjectDrawInfo, Components::MeshInstances> m_renderSyncObjectQuery;
    flecs::query<Components::Matrix, Components::Camera, Components::RenderViewRef> m_renderSyncCameraQuery;
    flecs::query<Components::Matrix, Components::Light> m_renderSyncLightQuery;
    flecs::query<> m_renderTransformUpdatedCleanupQuery;
    bool m_renderSyncQueriesBuilt = false;
    // Whether the frame of the last RunRenderResourceSyncStage was accepted: its transforms are then the last ones drawn.
    bool m_syncedTransformsDrawn = false;
    std::shared_ptr<br::render::SceneFrameSnapshot> m_completedSceneSnapshot;
    mutable std::mutex m_sceneSnapshotMutex;
    bool m_hasCommittedSceneSnapshot = false;
    std::atomic<bool> m_sceneTaskInFlight = false;
    // The previous frame's scene update task was still running when this frame came to schedule its own (sampling readiness):
    // the task in flight right after the frame scheduled it is the overlap working, not pending work.
    std::atomic<bool> m_sceneTaskBacklogged = false;
    std::atomic<bool> m_sceneTaskCompleted = false;
    uint64_t m_nextSceneSnapshotSequence = 1;
    uint64_t m_lastCommittedSceneSnapshotSequence = 0;
    uint64_t m_lastCompletedSceneSnapshotSequence = 0;
    uint64_t m_lastCommittedSceneSourceFrame = 0;
    double m_lastSceneTaskDurationMs = 0.0;
    double m_lastSceneTaskQueuedMs = 0.0;

    struct PendingSceneExplorerEdit {
        bool hasPosition = false;
        DirectX::XMFLOAT3 position = { 0.0f, 0.0f, 0.0f };
        bool hasUniformScale = false;
        float uniformScale = 1.0f;
    };

    struct SceneMutationHookEntry {
        uint64_t id = 0;
        std::function<void(Scene&)> hook;
        br::render::SceneMutationHookOptions options;
    };
    std::vector<SceneMutationHookEntry> m_sceneMutationHooks;
    uint64_t m_nextSceneMutationHookID = 1;
    bool m_cameraInputEnabled = true;

    std::mutex m_pendingSceneExplorerEditsMutex;
    std::unordered_map<uint64_t, PendingSceneExplorerEdit> m_pendingSceneExplorerEdits;
    struct ExternalMeshRegistration {
        std::shared_ptr<Material> material;
        MaterialRasterFlags rasterFlags = MaterialRasterFlagsNone;
    };
    std::unordered_map<uint64_t, ExternalMeshRegistration> m_externalMeshRegistrations;
    std::unordered_set<uint64_t> m_externalRegisteredMeshes;
    std::unordered_set<uint64_t> m_externalRegisteredMeshInstances;

    std::shared_ptr<org::runtime::IUploadPolicyService> m_uploadPolicyService = nullptr;
    uint64_t m_lastCLodVisibilityTelemetryRequestFrame = UINT64_MAX;
    bool m_clodTelemetryReadbackPending = false;
    bool m_clodRasterArgsReadbackPending = false;
    bool m_clodVisibleCounterReadbackPending = false;
    bool m_clodVisibleRecordsReadbackPending = false;
    bool m_clodReplayStateReadbackPending = false;
    bool m_loggedCLodVisibilityTelemetryEnabled = false;
    bool m_clodVisibilityTelemetryDebugEnabledByRenderer = false;
    uint64_t m_lastCLodVirtualShadowTelemetryRequestFrame = UINT64_MAX;
    bool m_clodVirtualShadowTelemetryReadbackPending = false;
    bool m_clodVirtualShadowWorkTelemetryReadbackPending = false;
    uint32_t m_virtualShadowCasterTelemetryReadbacksPending = 0u;
    bool m_loggedCLodVirtualShadowTelemetryEnabled = false;
    std::shared_ptr<CLodVirtualShadowFrameTelemetryState> m_clodVirtualShadowFrameTelemetry;

    class CoreResourceProvider : public org::IResourceProvider {
	public:
        std::shared_ptr<org::PixelBuffer> m_HDRColorTarget = nullptr;
		std::shared_ptr<org::PixelBuffer> m_upscaledHDRColorTarget = nullptr;
		std::shared_ptr<org::PixelBuffer> m_gbufferDilatedMotionVectors = nullptr;

		std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override { // TODO: don't use ifs
			if (key.ToString() == Builtin::Surface::DilatedMotion)
				return m_gbufferDilatedMotionVectors;
            if (key.ToString() == Builtin::Color::HDRColorTarget)
				return m_HDRColorTarget;
            if (key.ToString() == Builtin::PostProcessing::UpscaledHDR)
				return m_upscaledHDRColorTarget;
		
			spdlog::error("CoreResourceProvider: ProvideResource called with unknown key: {}", key.ToString());
			return nullptr;
        }

        std::shared_ptr<org::IResourceResolver> ProvideResolver(org::ResourceIdentifier const& key) override {
            return nullptr;
		}

        std::vector<org::ResourceIdentifier> GetSupportedKeys() override {
			return {
                Builtin::Surface::DilatedMotion,
                Builtin::Color::HDRColorTarget,
				Builtin::PostProcessing::UpscaledHDR,
			};
        }

        std::vector<org::ResourceIdentifier> GetSupportedResolverKeys() override {
            return {};
		}

        void Cleanup() {
			m_HDRColorTarget = nullptr;
			m_upscaledHDRColorTarget = nullptr;
			m_gbufferDilatedMotionVectors = nullptr;
        }
    };
	CoreResourceProvider m_coreResourceProvider;
};

#endif //DX12RENDERER_H
