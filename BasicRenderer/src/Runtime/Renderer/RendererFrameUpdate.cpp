//
// Created by matth on 6/25/2024.
//

#include "../shaders/PerPassRootConstants/lightCullingRootConstants.h"
#include "Runtime/GraphIntegration/TextureJobGraph.h"
#include "Runtime/GraphIntegration/EnvironmentJobGraph.h"
#include "OpenRenderGraph/Runtime.h"
#include <BasicRenderer/Renderer.h>
#include "Runtime/GraphIntegration/FrameBuild.h"
#include "OpenRenderGraph/GraphHost.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "Runtime/Publication/PersistentRendererPublication.h"

#define _USE_MATH_DEFINES
#include <optional>
#include <chrono>
#include <algorithm>
#include <math.h>
#include <atlbase.h>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <format>
#include <sstream>
#include <array>
#include <thread>
#include <future>
#include <unordered_map>
#include <unordered_set>
#include <typeindex>
#include <utility>

#include <rhi_debug.h>
#include <BasicTelemetry/Tracy.h>
#include <spdlog/spdlog.h>
#include "Utilities/Utilities.h"
#include "Runtime/Device/DeviceManager.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Lighting/PathTracing/PathTracePrograms.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/CLod/BrCLodInstanceChanges.h"
#include "Runtime/Resources/ResourceManager.h"
#include "Lighting/Environment/RenderPasses/EnvironmentFilterPass.h"
#include "PostProcessing/AmbientOcclusion/AmbientOcclusionSettings.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include "BasicRenderer/Extensions/RenderContext.h"
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Runtime/Frame/RendererFrameInputs.h"
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include "Runtime/Publication/BrModulePublicationService.h"
#include "Runtime/Publication/StateBuildRetry.h"
#include "Diagnostics/Telemetry/FrameTaskGraphTelemetry.h"
#include "Assets/Textures/Streaming/TextureImageTableArtifacts.h"
#include "BasicRenderer/Streaming/ViewStateArtifacts.h"
#include <BasicRenderer/Streaming/PoseState.h>
#include "BasicRenderer/Streaming/LightStateArtifacts.h"
#include "Runtime/GraphIntegration/StateProducerRegistrations.h"
#include <BasicRenderer/Diagnostics/NvPerfIntegration.h>
#include "OpenRenderGraph/OpenRenderGraph.h"
#include "BasicRenderer/Extensions/Buffers/DynamicBuffer.h"
#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Assets/MaterialTextureStreaming.h"
#include "Resources/TextureDescription.h"
#include "Diagnostics/Menu/Menu.h"
#include "Runtime/Device/DeletionManager.h"
#include "Runtime/Device/DescriptorHeapManager.h"
#include "Pipeline/PipelineState/CommandSignatureManager.h"
#include "Scene/ECS/RendererECSManager.h"
#include "Scene/Objects/IndirectCommandBufferManager.h"
#include "Scene/Objects/ObjectManager.h"
#include "Integrations/CLod/MeshManager.h"
#include "Lighting/Lights/LightManager.h"
#include "Lighting/Environment/EnvironmentManager.h"
#include "Animation/Skeletons/SkeletonManager.h"
#include "Runtime/IO/ReadbackManager.h"
#include "Runtime/IO/ReadbackCaptureService.h"
#include "Scene/Views/ViewManager.h"
#include "Scene/Objects/IndirectCommandBufferManager.h"
#include "Integrations/Materials/Store/MaterialManager.h"
#include "Assets/Textures/Streaming/TextureStreamingManager.h"
#include "Terrain/Residency/TerrainManager.h"
#include "Assets/Textures/TextureFactory.h"
#include "Utilities/MathUtils.h"
#include "Lighting/Environment/EnvironmentManager.h"
#if BASICRENDERER_HAS_INTEROP_VALIDATION
#endif
#include "PostProcessing/ToneMapping/TonemapTypes.h"
#include "../../../generated/BuiltinResources.h"
#include "Resources/ResourceIdentifier.h"
#include "Runtime/GraphIntegration/RenderGraphBuildHelper.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include <ORGClusterLOD/Runtime/CLodRayTracing.h>
#include <ORGClusterLOD/Runtime/CLodListDemand.h>
#include "PostProcessing/Upscaling/UpscalingManager.h"
#include "PostProcessing/FidelityFX/FFXManager.h"
#include "Runtime/IO/DirectStorageManager.h"
#include "Render/Runtime/OpenRenderGraphSettings.h"
#include <BasicRenderer/Diagnostics/OutputTypes.h>
#include "Runtime/GraphIntegration/IOExtension.h"
#include <BasicRenderer/Extensions/VirtualShadowCasterProvider.h>
#include "BasicRenderer/Diagnostics/CLodTelemetry.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include "Render/Runtime/ScopedActiveGraphServices.h"
#include "Resources/Resource.h"
#include <BasicRenderer/Extensions/ResourceComponent.h>
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include "Resources/DynamicResource.h"
#include "Resources/ExternalTextureResource.h"
#include "Render/MemoryIntrospectionBackend.h"
#include "Render/Runtime/UploadPolicyServiceAccess.h"
#include "Runtime/Scheduling/TbbTaskService.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "BasicRenderer/Pipeline/MeshDrawWorkload.h"
#include "Scene/Objects/IndirectStateArtifacts.h"
#include "Integrations/Materials/Store/MaterialStateArtifacts.h"
#include "Assets/Textures/Streaming/TextureBindingArtifacts.h"
#include "Terrain/Residency/TerrainStateArtifacts.h"
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include <BasicRenderer/Streaming/StaticSceneArtifacts.h>
#include "Integrations/CLod/GeometryBufferStateArtifacts.h"
#include "Scene/Objects/ObjectBufferStateArtifacts.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include "BasicRenderer/Diagnostics/TerrainRvtTelemetry.h"
#include "Camera/Lens/LensManager.h"
#include "Camera/Lens/GhostFlareManager.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include <ORGMaterials/Materials.h>


void Renderer::Update(float elapsedSeconds) {
    if (m_deterministicSamplingMode) {
        elapsedSeconds = 0.0f;
    }
    BT_ZONE_SCOPE("Renderer::Update");
    m_updateBegin = std::chrono::steady_clock::now();
    // What earlier frames handed to the runtime's deleter thread is freed now, in one pass: posting doesn't wake it.
    if (m_orgRuntime) m_orgRuntime->WakeDeleter();
    // Capture input before camera application clears the per-frame mouse delta.
    // Used only by the opt-in camera telemetry stream below.
    const auto cameraTelemetryMovement = movementState;
    const float cameraTelemetryPitch = verticalAngle;
    const float cameraTelemetryYaw = horizontalAngle;
    // The previous accepted owner remains retained by its queued graph work.
    // Clear the renderer-side alias so any early return applies backpressure
    // instead of rendering the preceding logical frame twice.
    m_frameInputs.reset();
    org::BufferBase::ScopedBackingMutation frameBoundaryBackingMutation;

	PSOManager::GetInstance().PublishPendingLivePipelines();
	// Upscaler configurations and SSSR contexts whose last graph retired (M5 step 3).
	UpscalingManager::GetInstance().CollectRetired();
	FFXManager::GetInstance().CollectRetired();
    // Readbacks whose copies completed, every Update: some complete work a frame waits for (BC7 texture compression
    // feeds material publication, which gates the frame), so they cannot wait for a frame to be presented.
    if (m_readbackCaptures) m_readbackCaptures->ProcessCompleted();
	// One log line per batch of shader requests (startup, a reload), once nothing waits on a compile: what they cost.
	if (br::shaderstore::HasUnreportedRequests() && GetPendingShaderCompileCount() == 0) {
		br::shaderstore::FinishBatchWhenSettled();
	}

    BeginFrameTaskGraphCapture();

    const auto runCapturedStage = [this](const char* stageName, auto&& stageFn) {
        const auto stageStart = std::chrono::steady_clock::now();
        try {
            stageFn();
        } catch (const std::exception& error) {
            throw std::runtime_error(std::string("Renderer::Update stage '") + stageName + "' failed: " + error.what());
        }
        const auto stageEnd = std::chrono::steady_clock::now();
        RecordFrameTaskStage(stageName, br::telemetry::CpuTaskDomain::MainThread, stageStart, stageEnd);
    };

    runCapturedStage("PublishDeferredBackingResizesEarly", []() {
        BT_ZONE_SCOPE("Renderer::Update::PublishDeferredBackingResizesEarly");
        // Publication is opportunistic at the frame boundary. Waiting here
        // defeats the asynchronous resize path and can park the render thread
        // behind backing creation for tens of milliseconds.
        (void)org::PublishReadyDeferredBackingResizes(false);
    });

    if (!IsSceneReadyForFrame()) {
        return;
    }

    // O(1) unless a lens self-test is reading back: the lens itself is built and published off this thread.
    if (m_lensManager) m_lensManager->OnFrame(currentRenderGraph);
    // O(1) too: a new lens revision wakes the ghost flares' worker; a flare self-test reads back.
    if (m_ghostFlareManager) m_ghostFlareManager->OnFrame(currentRenderGraph);
    // O(1): every few frames, a readback of the light culling's overflow counters.
    if (m_pLightManager) m_pLightManager->PollCullingStats(currentRenderGraph);

    if (m_shaderReloadRequested) {
        runCapturedStage("ShaderReload", [&]() {
            BT_ZONE_SCOPE("Renderer::Update::ShaderReload");
            spdlog::info("Renderer: draining GPU work before shader reload.");
            StallPipeline("shader reload");
            std::string rebuildError;
            if (PSOManager::GetInstance().RebuildAllPipelines(rebuildError)) {
                RequestGraphRebuild("shader reload");
            } else {
                spdlog::error("Renderer: global PSO rebuild failed: {}", rebuildError);
            }
            m_shaderReloadRequested = false;
        });
    }

    runCapturedStage("SceneExplorerEdits", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::SceneExplorerEdits");
        if (!m_externalSceneMode) {
            RunSceneMutationHooks();
            FlushPendingSceneExplorerEdits();
        }
    });
    if (m_externalSceneMode) {
        runCapturedStage("ExternalScene", []() {
            BT_ZONE_SCOPE("Renderer::Update::ExternalScene");
        });
    } else if (m_sceneRenderOverlapEnabled) {
        if (NeedsSceneSnapshotBootstrap()) {
            runCapturedStage("BootstrapSceneSnapshot", [&]() {
                BT_ZONE_SCOPE("Renderer::Update::BootstrapSceneSnapshot");
                ApplyPrimaryCameraInput(elapsedSeconds);
                RunTransformPropagationStage();
                BootstrapCommittedSceneSnapshot();
            });
        } else {
            runCapturedStage("CommitSceneSnapshot", [&]() {
                BT_ZONE_SCOPE("Renderer::Update::CommitSceneSnapshot");
                CommitCompletedSceneSnapshot();
            });
        }
    } else {
        runCapturedStage("SynchronousSceneUpdate", [&]() {
            BT_ZONE_SCOPE("Renderer::Update::SynchronousSceneUpdate");
            ApplyPrimaryCameraInput(elapsedSeconds);
            RunTransformPropagationStage();
            RunSceneBridgeSyncStage();
        });
    }

    runCapturedStage("SceneRetirements", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::SceneRetirements");
        ReleaseRetiredSceneResources();
    });

    runCapturedStage("AnimationUpdate", [&]() {
		m_pSkeletonManager->BeginFrame(m_totalFramesRendered);
        if (m_externalSceneMode) {
            m_pSkeletonManager->UpdateAllDirtyInstances();
        } else {
            RunAnimationUpdateStage(elapsedSeconds);
        }
    });
    ReconfigureUpscalerIfRequested();
    // Flush deferred functions before rebuilding the render graph so that
    // deferred state changes (e.g. environment creation from SetEnvironmentInternal)
    // are visible when the graph is constructed.
    if (!m_preFrameDeferredFunctions.empty()) {
        runCapturedStage("DeferredWorkEarly", [&]() {
            BT_ZONE_SCOPE("Renderer::Update::DeferredWorkEarly");
            m_preFrameDeferredFunctions.flush();
        });
    }
    SyncOpenRenderGraphSettings(m_numFramesInFlight);
    m_preparationFrameIndex = m_frameIndex;
    ApplyPendingPipelineReplacement();

    // The light grid's index buffer and culling records (BuildLightClusteringPipeline): grow them past what the last
    // readback of the culling counters needed, and past the active light count, and rebuild the graph. Until then the
    // froxels that find no room keep their opaque lights first and the rest are counted as dropped.
    if (m_pLightManager) {
        auto& settings = SettingsManager::GetInstance();
        const auto grow = [&](const char* name, uint32_t minimum, uint64_t needed, const char* what) {
            const uint32_t capacity = std::max(minimum, settings.getSettingGetter<uint32_t>(name)());
            if (needed <= capacity) return;
            uint64_t grown = capacity;
            while (grown < needed + needed / 4u) grown *= 2u;
            grown = std::min<uint64_t>(grown, 1ull << 30);
            spdlog::info("Renderer: light grid {} {} -> {} (needed {}); rebuilding the graph", what, capacity, grown, needed);
            settings.getSettingSetter<uint32_t>(name)(static_cast<uint32_t>(grown));
            RequestGraphRebuild(std::string("light grid ") + what + " grown", br::render::HostEpochMaskOf({ br::render::kShadingEpoch }));
        };
        grow(LightGridIndexCapacitySettingName, LightGridMinIndexCapacity, m_pLightManager->GetCullingStats().maxNeededLights, "index entries");
        grow(LightGridRecordCapacitySettingName, LightGridMinRecordCapacity, m_pLightManager->GetNumLights(), "culling records");
    }

    // O(1): the material programs' coverage dispatch, which every pipeline tracing CLod's BVH compiles with (CLodRtHitDefines,
    // OP6.3c), changed: a programmable coverage was bound or its set grew. Those pipelines are declared again by a new graph;
    // until it is attached, a ray hit on a case the old dispatch lacks takes the row's own test (W16).
    {
        static uint64_t coverageDispatch = 0u;
        const auto dispatch = br::render::BrMaterialCoverageDispatchTarget();
        const uint64_t id = dispatch ? dispatch->id : 0u;
        if (id != coverageDispatch) {
            const bool first = coverageDispatch == 0u && !currentRenderGraph;
            coverageDispatch = id;
            // Its raster buckets declare the provider resource sets while there is a dispatch.
            br::render::RefreshBrCLodRasterInterface();
            if (!first) RequestGraphRebuild(std::format("material coverage dispatch {:016x}", id));
        }
    }
    // O(1): whether any material row is ray translucent (D173: BR_RAY_TRANSLUCENT_ROWS in CLodRtHitDefines) changed. The ray passes'
    // pipelines are declared again by a new graph; until it is attached, a translucent row's hits take its coverage as a test.
    {
        static int translucentRows = -1;
        const int now = br::render::BrMaterialRayTranslucentRows() ? 1 : 0;
        if (now != translucentRows) {
            const bool first = translucentRows < 0 && !currentRenderGraph;
            translucentRows = now;
            if (!first) RequestGraphRebuild(std::format("material ray translucent rows {}", now != 0 ? "present" : "absent"));
        }
    }
    // O(1): whether any program the path tracer gives a hit group transmits changed (D136: PATH_TRACE_SCENE_TRANSMITS, which
    // MakePathTraceState reads). A new graph makes the path tracer's state again.
    {
        static int sceneTransmits = -1;
        const int now = br::render::PathTraceSceneTransmits() ? 1 : 0;
        if (now != sceneTransmits) {
            const bool first = sceneTransmits < 0 && !currentRenderGraph;
            sceneTransmits = now;
            if (!first) RequestGraphRebuild(std::format("path tracer programs {} transmission", now != 0 ? "with" : "without"));
        }
    }
    // O(1) but for a growth: the material programs' provider resource sets grew (OP8.2, BrProviderResources.h): a program reading
    // a set the passes do not declare was bound. The passes declare the new union from the next graph, CLod's displacement
    // interface first; until it is attached the table holds the program and the displacement dispatch stays.
    if (const uint64_t pending = br::render::BrProviderResourcesPending(); pending != 0u) {
        const auto requested = br::render::RequestBrProviderResources();
        br::render::RefreshBrCLodDisplacementInterface();
        br::render::RefreshBrCLodRasterInterface();
        RequestGraphRebuild(std::format("material provider resources (revision {})", requested->revision));
    }
    // The compose passes and the lists they read are in the graph from the first object that opts into an overlay source
    // (OP7.6; BrMaterialComposeRowsSeen). Their pipelines include every registered source's dispatch
    // (BrMaterialComposeFieldDefines), so with them a source that registers changes the graph too. Later opt-ins and opt-outs
    // change no graph.
    {
        static const ::org::materials::OverlaySourceSet* overlaySources = nullptr;
        static bool composing = false;
        const auto sources = br::render::MaterialOverlaySources();
        const bool sourcesChanged = sources.get() != overlaySources;
        const bool now = br::render::BrMaterialComposeRowsSeen();
        const bool started = now && !composing;
        overlaySources = sources.get();
        composing = now;
        if (currentRenderGraph || FrameBuildInFlight()) {
            if (started) RequestGraphRebuild("first object with an overlay");
            else if (now && sourcesChanged) RequestGraphRebuild("overlay source registered");
        }
    }
    // O(1) but for a change: the lists of CLod's culling were too short for a frame, or have been far too long for a while. The next graph
    // has them at their new length.
    {
        static uint64_t listCapacities = 0u;
        if (const uint64_t now = org::clod::CLodListCapacityRevision(); now != listCapacities && currentRenderGraph) {
            listCapacities = now;
            RequestGraphRebuild("CLod culling lists resized", br::render::HostEpochMaskOf({ br::render::kVisibilityEpoch, br::render::kShadingEpoch }));
        }
    }
    // A capture after a pass the graph has no copy for yet adds one: a structural change.
    if (m_readbackCaptures && m_readbackCaptures->ConsumeRebuildRequest()) RequestGraphRebuild("readback capture site added");
    // For tests: BASICRENDERER_REBUILD_GRAPH_EVERY=<N> rebuilds the graph every N frames.
    {
        static const unsigned long every = [] {
            const char* value = std::getenv("BASICRENDERER_REBUILD_GRAPH_EVERY");
            return value ? std::strtoul(value, nullptr, 10) : 0ul;
        }();
        static unsigned long frames = 0ul;
        if (every != 0ul && currentRenderGraph && ++frames % every == 0ul) RequestGraphRebuild("forced by BASICRENDERER_REBUILD_GRAPH_EVERY");
    }
    // The consolidation point: a finished graph build is attached here, and the graph changes requested since the last build
    // started start one (ConsolidateFrameGraph). The build itself runs on the build thread while this graph keeps rendering.
    runCapturedStage("RenderGraphBuild", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::RenderGraphBuild");
        const auto consolidationBegin = std::chrono::steady_clock::now();
        ConsolidateFrameGraph();
        m_frameGraphExecutionTiming.consolidationMs +=
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - consolidationBegin).count();
    });
    runCapturedStage("RenderResourceSync", [&]() {
        RunRenderResourceSyncStage();
    });

    auto& world = RendererECSManager::GetInstance().GetWorld();

    auto camera = GetValidatedPrimaryRenderCamera(false);
    if (!camera) {
        camera = GetValidatedPrimaryRenderCamera(true);
    }
    if (!camera) {
        spdlog::warn("Renderer: bridged primary camera is unavailable after scene sync. Skipping frame update work.");
        return;
    }
    // m_context was captured by the previous Render. A resize since then recreated the primary view and its depth maps.
    m_context.primaryViewID = camera.get<Components::RenderViewRef>().viewID;
    if (const auto* depthMap = camera.try_get<Components::DepthMap>()) {
        m_context.primaryDepthMap = *depthMap;
    }
    unsigned int cameraIndex = m_pViewManager->Get(camera.get<Components::RenderViewRef>().viewID)->gpu.cameraBufferIndex;

    runCapturedStage("WaitForFrame", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::WaitForFrame");
        const auto waitBegin = std::chrono::steady_clock::now();
        WaitForFrame(m_preparationFrameIndex);
        m_lastWaitForFrameMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waitBegin).count();
        // Here, not in FrameMaintenance: Update can return before that (publication backpressure). The passes follow there.
        if (m_lastWaitForFrameMs > 50.0) {
            org::runtime::MemoryBudgetStats memory{};
            if (auto* statisticsService = m_orgRuntime->Statistics().get()) memory = statisticsService->GetMemoryBudgetStats();
            spdlog::warn("Renderer hitch: frame {} waited {:.1f} ms for the GPU; VRAM {} of {} MiB", m_totalFramesRendered, m_lastWaitForFrameMs,
                memory.usageBytes >> 20u, memory.budgetBytes >> 20u);
        }
        if (m_pObjectManager) {
            const std::uint64_t retireDelayFrames = static_cast<std::uint64_t>(m_numFramesInFlight) + 1u;
            const std::uint64_t safeFrameNumber = m_totalFramesRendered > retireDelayFrames
                ? m_totalFramesRendered - retireDelayFrames
                : 0u;
            m_pObjectManager->PublishDeferredRetireCompletedFrame(safeFrameNumber, retireDelayFrames);
        }
        RendererECSManager::GetInstance().FlushDeferredWorldOperations();

		// Retire upload pages only after the previous use of this frame slot has
		// completed, and before CompileFrame can assign newly recorded uploads to
		// the slot.  Doing this in FrameMaintenance (after RenderGraph::Update)
		// recycled current-frame staging pages before RenderGraph::Execute had
		// submitted their copies.
		// The frame graph host retires upload pages by its own run leases (ExecuteFrame); a second release here by the
		// renderer's slot would free pages a run still uses.
		// Descriptor releases and deferred deletions whose submission frontier the GPU reached.
		if (m_orgRuntime) m_orgRuntime->Retire();
        });

    runCapturedStage("CommitPublishedRendererState", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::CommitPublishedRendererState");
        try {
            if (m_rendererStatePublisher) {
                auto commit = [&] {
                    BT_ZONE_SCOPE("Renderer::Update::CommitPublishedRendererState::PublisherCommit");
                    return m_rendererStatePublisher->Commit(m_preparationFrameIndex);
                }();
				if (m_asyncStateGraph && m_asyncStateGraph->TraceActive()) {
					m_asyncStateGraph->TraceEvent(
						commit.committed ? br::render::AsyncStateGraphTraceEventID::ManifestCommitAccepted :
							br::render::AsyncStateGraphTraceEventID::ManifestCommitUnchanged,
						{ br::render::ArtifactKind::FrameManifest, 0, 0 },
						commit.state ? commit.state->epoch : 0, 0,
						{ { m_preparationFrameIndex } });
					if (commit.committed && commit.state) {
						for (std::size_t index = 0; index < br::render::kPublishedFragmentCount; ++index) {
							const auto& fragment = commit.state->Fragment(
								static_cast<br::render::PublishedFragmentKind>(index));
							if (!fragment.publicationRoot) continue;
							m_asyncStateGraph->TraceEvent(br::render::AsyncStateGraphTraceEventID::ManifestFragmentCommitted,
								fragment.publicationRoot.address, fragment.publicationRoot.revision,
								fragment.publicationRoot.generation,
								{ { commit.state->epoch, m_preparationFrameIndex, index } });
						}
					}
				}
                {
                    BT_ZONE_SCOPE("Renderer::Update::CommitPublishedRendererState::InstallFrameLease");
                m_context.publishedRendererState = commit.state;
                m_context.publishedManifestLease = commit.lease;
                }
                // Opt-in (BR_MODULE_PUBLICATION_VALIDATE): the frame's module groups each hold one post's versions.
                if (m_modulePublications && m_modulePublications->Validating() && commit.lease)
                    m_modulePublications->ValidateFrame(*commit.lease);
                if (commit.committed && commit.state) {
                    // Versioned table families need the same publication
                    // acknowledgement as object/material tables. Without it,
                    // their bounded backing rings retain the original active
                    // generation forever; after a few camera updates the next
                    // view build suspends permanently on ring exhaustion.
                    const auto acknowledgeTables = [](const auto& families, const auto& state) {
                        if (!state) return;
                        const auto count = (std::min)(families.size(), state->tableVersions.size());
                        for (std::size_t i = 0; i < count; ++i) {
                            if (families[i]) families[i]->Acknowledge(state->tableVersions[i]);
                        }
                    };
                    acknowledgeTables(m_lightTableFamilies,
                        commit.state->lights.payload.Get<br::render::PublishedLightTableState>());
                    const auto poseState = commit.state->poses.payload.Get<br::render::PublishedPoseState>();
                    acknowledgeTables(m_poseTableFamilies, poseState);
                    if (m_modulePublications) m_modulePublications->Acknowledge(*commit.state);
                    if (poseState && m_pSkeletonManager) {
                        for (const auto& version : poseState->tableVersions)
                            m_pSkeletonManager->AcknowledgeInverseBindGraphState(version);
                    }
                }
                if (m_modulePublications) m_modulePublications->RetryFailed();
                if (m_rendererStateRequests) {
                    m_rendererStateRequests->RefreshPublication();
                }
                if (commit.committed && commit.state && m_asyncStateGraph) {
                    auto publishedVersions = std::make_shared<
                        std::vector<br::render::ArtifactVersionID>>();
                    for (std::size_t index = 0; index < br::render::kPublishedFragmentCount; ++index) {
                        const auto& fragment = commit.state->Fragment(
                            static_cast<br::render::PublishedFragmentKind>(index));
                        if (fragment.publicationBundle) {
                            for (const auto& version : fragment.publicationBundle->versions) {
                                if (version && !std::ranges::contains(*publishedVersions, version))
                                    publishedVersions->push_back(version);
                            }
                        } else if (fragment.publicationRoot) {
                            publishedVersions->push_back(fragment.publicationRoot);
                        }
                    }
                    // The acknowledgement is deliberately level-triggered: a
                    // version whose node is not yet in a publishable state is
                    // skipped by the graph and must be re-acknowledged by the next
                    // commit. Sending only the delta against the previous commit
                    // turns such a skip into a permanent loss of publication.
                    // MarkPublished itself now ignores already-published versions.
                    const bool acknowledgementSubmitted =
                        TaskSchedulerManager::GetInstance().Submit(
                        m_rendererStateCommitScope, TaskLane::FrameCritical,
                        TaskDomain::GraphPublication, "RendererStatePublisher::MarkPublished",
                        [stateGraph = m_asyncStateGraph.get(), publishedVersions](
                            const br::TaskContext& context) {
                            if (!context.StopRequested() && stateGraph) {
                                stateGraph->MarkPublished(*publishedVersions);
                            }
                        });
                    if (!acknowledgementSubmitted) {
                        spdlog::warn("Renderer-state graph publication acknowledgement was rejected");
                    }
                }
                // Every commit, not only those with deferred cleanup: a manifest
                // that installs covering geometry may carry no deferred work.
                if (commit.committed && commit.state && m_pObjectManager) {
                    m_pObjectManager->ObserveResidentGeometry(*commit.state);
                }
                if (commit.HasDeferredWork()) {
                    BT_ZONE_SCOPE("Renderer::Update::CommitPublishedRendererState::ScheduleDeferredCommit");
                    auto* objectManager = commit.committed ? m_pObjectManager.get() : nullptr;
					auto* meshManager = commit.committed ? m_pMeshManager.get() : nullptr;
					auto* materialManager = commit.committed ? m_pMaterialManager.get() : nullptr;
                    auto committedState = commit.committed ? commit.state : nullptr;
                    // Publication acknowledgement advances object-buffer mutation
                    // coverage and wakes the next admissible graph cut.  Keeping it
                    // in Background/Cleanup allowed an import-time cleanup flood to
                    // strand otherwise committed renderer state indefinitely.  Run
                    // the deferred handoff off-thread in the serialized renderer-
                    // state domain, where streaming work has bounded precedence.
                    const bool submitted = TaskSchedulerManager::GetInstance().Submit(
                        m_rendererStateCommitScope, TaskLane::Streaming, TaskDomain::RendererState,
                        "RendererStatePublisher::DeferredCommit",
						[commit = std::move(commit), objectManager, meshManager, materialManager,
                            committedState = std::move(committedState)](
                            const br::TaskContext& context) mutable {
                            auto deferred = std::move(commit);
                            auto state = std::move(committedState);
                            if (context.StopRequested()) return;
                            if (objectManager && state) {
                                objectManager->AcknowledgePublishedBufferState(state);
                            }
							if (meshManager && state) {
								meshManager->AcknowledgePublishedBufferState(state);
							}
							if (materialManager && state) {
								materialManager->AcknowledgePublishedTextureImageTable(state);
							}
                            deferred.RunDeferred();
                        });
                    if (!submitted) {
                        spdlog::warn("Renderer-state deferred commit cleanup was rejected by the scheduler");
                    }
                }
            } else {
                m_context.publishedRendererState.reset();
                m_context.publishedManifestLease.reset();
            }
        } catch (const std::exception& exception) {
            spdlog::critical("CommitPublishedRendererState: publisher Commit failed: {}", exception.what());
            throw;
        }
		if (m_pMaterialManager) {
			BT_ZONE_SCOPE("Renderer::Update::CommitPublishedRendererState::ActivateMaterials");
			(void)m_pMaterialManager->TryActivatePublishedMaterialState(
				m_context.publishedRendererState);
		}
		if (m_sceneIngestionServices.sceneAssetRequests) {
			BT_ZONE_SCOPE("Renderer::Update::CommitPublishedRendererState::ActivateTerrain");
			(void)m_sceneIngestionServices.sceneAssetRequests->ActivatePublishedTerrainState(
				m_context.publishedRendererState);
		}
		// CLod's transparent geometry on demand (SetCLodAlphaOnDemand, D141): once, when the published scene first has a CLod
		// transparent workload.
		if (m_clodAlphaOnDemand && m_context.publishedRendererState) {
			const auto indirect = m_context.publishedRendererState->indirectWorkloads.payload.Get<br::render::PublishedIndirectState>();
			const bool transparent = indirect && std::ranges::any_of(indirect->workloads, [](const br::render::PublishedIndirectWorkload& w) {
				return w.count != 0u && w.key.renderPhase == Engine::Primary::CLodTransparentPass;
			});
			if (transparent) {
				m_clodAlphaOnDemand = false;
				spdlog::info("Renderer: the scene has blended CLod geometry; adding CLod's transparent geometry (ClusterLodAlphaTechnique)");
				const auto add = [](br::pipeline::PipelineRecipe& recipe) {
					if (recipe.Contains<br::pipeline::ClusterLodAlphaTechnique>()) return false;
					recipe.AddInOrder<br::pipeline::ClusterLodAlphaTechnique>(
						recipe.Options<br::pipeline::ClusterLodTechnique>());
					return true;
				};
				// The path-traced recipe has no transparent geometry (MakePathTracedRecipe): the raster recipe waiting for raster to
				// come back gets it, as the raster settings do (WriteRecipeSetting).
				if (m_rasterRecipeBeforePathTracing) add(*m_rasterRecipeBeforePathTracing);
				if (!m_pathTracing) {
					auto recipe = GetPipelineRecipeForMutation();
					if (add(recipe)) RequestPipelineReplacement(std::move(recipe));
				}
			}
		}
    });

	// Final material bindings are published only after the reusable frame slot is
	// known idle. The transfer service pumps its own graphics work here, before
	// material-buffer uploads are captured by CompileFrame.
	if (m_pMaterialManager) {
		runCapturedStage("MaterialTexturePublication", [&]() {
			BT_ZONE_SCOPE("Renderer::Update::MaterialTexturePublication");
			m_pMaterialManager->ProcessPendingMaterialUpdates(m_totalFramesRendered + 1u);
		});
	}

    if (m_dynamicBackbuffer && m_swapChainReady && m_frameIndex < m_backbufferResources.size()) {
        m_dynamicBackbuffer->SetResource(m_backbufferResources[m_frameIndex]);
    }

    auto& resourceManager = ::ResourceManager::GetInstance();
    // The attached graphs' sizes (M5 step 4): their light grid and passes were built for these.
    const auto attachedResolution = AttachedResolution();
    auto res = attachedResolution.render;
    runCapturedStage("PerFrameBuffer", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::PerFrameBuffer");
        // Those of the light tables this frame reads, which trail the scene's lights.
        const auto publishedLights = m_context.publishedRendererState
            ? m_context.publishedRendererState->lights.payload.Get<br::render::PublishedLightTableState>() : nullptr;
        const br::render::FrameLights lights = br::render::SelectFrameLights(publishedLights.get(), m_pLightManager->GetFrameLights());
        // The VSM debug views show the chosen light's virtual shadow map, else the sun's. The lights that have one are
        // published for the menu's choice when they change.
        auto& settings = SettingsManager::GetInstance();
        const auto debugLights = m_pLightManager->GetVirtualShadowDebugLights();
        std::vector<uint32_t> debugLightIndices;
        std::vector<std::string> debugLightLabels;
        debugLightIndices.reserve(debugLights.size());
        debugLightLabels.reserve(debugLights.size());
        for (const auto& light : debugLights) {
            debugLightIndices.push_back(light.lightIndex);
            debugLightLabels.push_back(light.label);
        }
        if (settings.getSettingGetter<std::vector<std::string>>(org::vsm::VsmDebugLightLabelsSettingName)() != debugLightLabels) {
            settings.getSettingSetter<std::vector<uint32_t>>(org::vsm::VsmDebugLightIndicesSettingName)(debugLightIndices);
            settings.getSettingSetter<std::vector<std::string>>(org::vsm::VsmDebugLightLabelsSettingName)(debugLightLabels);
            for (const auto& label : debugLightLabels) {
                spdlog::info("VSM debug light choice: {}", label);
            }
        }
        // The frame's texture image table, which shaders read through the per-frame buffer (M6 step 5).
        if (const auto* textureStreaming = m_pMaterialManager ? m_pMaterialManager->GetTextureStreamingManager() : nullptr)
            resourceManager.SetTextureImageTableDescriptorIndex(
                textureStreaming->PublishedImageTableDescriptorIndex(m_context.publishedRendererState));
        // Lighting leaves the subsurface to the ray traced passes only while they can trace: until the scene has a BVH, its local
        // fallback stays in the diffuse, and the trace writes nothing lit (it reads the same flag).
        bool subsurfaceRayTraced = false;
        if (m_rayTracedSubsurfaceAttached && m_clodRayTracingSystem) {
            std::scoped_lock rayTracingLock(m_clodRayTracingSystem->FrameOperationMutex());
            subsurfaceRayTraced = m_clodRayTracingSystem->HasTlas();
        }
        resourceManager.SetSubsurfaceRayTraced(subsurfaceRayTraced);
        resourceManager.SetMaterialStoragePost(m_pMaterialManager
            ? m_pMaterialManager->ProgramStoragePost(m_context.publishedRendererState.get()) : 0u);
        const uint32_t requestedDebugLight = settings.getSettingGetter<uint32_t>(org::vsm::VsmDebugLightSettingName)();
        const uint32_t vsmDebugLightIndex =
            std::ranges::find(debugLightIndices, requestedDebugLight) != debugLightIndices.end() ? requestedDebugLight : lights.sunLightIndex;
        resourceManager.UpdatePerFrameBuffer(cameraIndex, lights.lightCount, lights.sunLightIndex, lights.sunLightSlot,
            lights.directionalLightCount, vsmDebugLightIndex, { res.x, res.y },
            AttachedLightGrid(),
            static_cast<uint32_t>(m_totalFramesRendered), elapsedSeconds);
    });

    static const basic_telemetry::Callsite captureFrameInputsCallsite("Renderer::Update::CaptureFrameInputs");
    std::optional<basic_telemetry::Scope> captureFrameInputsScope;
    captureFrameInputsScope.emplace(captureFrameInputsCallsite);
    const Components::DrawStats& drawStats = world.get<Components::DrawStats>();
    auto renderRes = attachedResolution.render;
    auto outputRes = attachedResolution.output;
    UpdateContext updateData{};
    updateData.publishedRendererState = m_context.publishedRendererState;
    updateData.publishedManifestLease = m_context.publishedManifestLease;
    updateData.drawStats = drawStats;
    if (m_pObjectManager) updateData.movedObjectRows = m_pObjectManager->CaptureMovedRows(updateData.publishedRendererState.get());
    {
        BT_ZONE_SCOPE("Renderer::Update::CaptureFrameInputs::StreamingStats");
        updateData.materialTextureStreamingStats = m_pMaterialManager
            ? m_pMaterialManager->GetMaterialTextureStreamingStats()
            : MaterialTextureStreamingStats{};
    }
    updateData.environmentWork = m_environmentWorkServices;
    updateData.environmentRevision = ComputeEnvironmentRevision();
    {
        BT_ZONE_SCOPE("Renderer::Update::CaptureFrameInputs::EnvironmentTelemetry");
        m_environmentWorkServices.PublishTelemetry();
    }
    updateData.clodRayTracingSystem = m_clodRayTracingSystem;
    updateData.outputType = SettingsManager::GetInstance()
        .getSettingGetter<unsigned int>("outputType")();
    updateData.tonemapType = SettingsManager::GetInstance()
        .getSettingGetter<unsigned int>("tonemapType")();
    {
        const LightGridShape lightGrid = AttachedLightGrid();
        updateData.lightClusterSize = { lightGrid.tilesX, lightGrid.tilesY, lightGrid.slices };
    }
    updateData.lighting = {
        .imageBasedLightingEnabled = SettingsManager::GetInstance()
            .getSettingGetter<bool>("enableImageBasedLighting")(),
        .punctualLightingEnabled = SettingsManager::GetInstance()
            .getSettingGetter<bool>("enablePunctualLighting")(),
        .shadowingMode = !m_pipelineRecipe.Contains<br::pipeline::ClusterLodShadowTechnique>() ? ShadowingMode::None
            : StochasticLightingActive() ? ShadowingMode::StochasticRayTraced : ShadowingMode::VirtualShadowMaps,
        // From the recipe: while path tracing, the settings hold what raster will use (RecipeSettings).
        .screenSpaceAOMode = m_pipelineRecipe.Contains<br::pipeline::GtaoTechnique>() ? br::ambient_occlusion::ReadScreenSpaceAOMode()
            : ScreenSpaceAOMode::Off,
        .clusteredLightingEnabled = AttachedClusteredLighting() };
    {
    BT_ZONE_SCOPE("Renderer::Update::CaptureFrameInputs::Settings");
    updateData.proceduralWind = {
        .displacementScale = SettingsManager::GetInstance().getSettingGetter<float>(
            ProceduralWindDisplacementScaleSettingName)(),
        .innerRadius = SettingsManager::GetInstance().getSettingGetter<float>(
            ProceduralWindInnerRadiusSettingName)(),
        .outerRadius = SettingsManager::GetInstance().getSettingGetter<float>(
            ProceduralWindOuterRadiusSettingName)(),
        .skeletonLodQualityCurve = SettingsManager::GetInstance().getSettingGetter<std::vector<float>>(
            ProceduralWindSkeletonLodQualityCurveSettingName)(),
        .skeletonLodStaticCutoff = SettingsManager::GetInstance().getSettingGetter<float>(
            ProceduralWindSkeletonLodStaticCutoffSettingName)(),
        .skeletonLodHysteresis = SettingsManager::GetInstance().getSettingGetter<float>(
            ProceduralWindSkeletonLodHysteresisSettingName)(),
        .forcedSkeletonLod = SettingsManager::GetInstance().getSettingGetter<int32_t>(
            ProceduralWindForcedSkeletonLodSettingName)(),
        .skeletonLodCapacityTarget = SettingsManager::GetInstance().getSettingGetter<float>(
            ProceduralWindSkeletonLodCapacityTargetSettingName)(),
        .skeletonLodLateReserve = SettingsManager::GetInstance().getSettingGetter<float>(
            ProceduralWindSkeletonLodLateReserveSettingName)(),
        .occlusionCullingEnabled = SettingsManager::GetInstance().getSettingGetter<bool>(
            "enableOcclusionCulling")() };
    }
    const auto publishedMaterialState = updateData.publishedRendererState
        ? updateData.publishedRendererState->materials.payload
            .Get<br::render::PublishedMaterialState>()
        : nullptr;
    if (publishedMaterialState) {
        updateData.preparedRasterBucketFlags.assign(
            publishedMaterialState->rasterBucketFlags.begin(), publishedMaterialState->rasterBucketFlags.end());
        updateData.preparedRasterBucketCount =
            static_cast<uint32_t>(updateData.preparedRasterBucketFlags.size());
        basic_telemetry::AddCounter("SARP.FrameInputs.PublishedRasterBuckets");
    }
    updateData.windPaletteService = m_pSkeletonManager;
    if (m_pMeshManager) updateData.skinDisplacementBounds = m_pMeshManager->SkinDisplacementBounds();
    updateData.textureDescriptorHeap = m_context.textureDescriptorHeap;
    updateData.samplerDescriptorHeap = m_context.samplerDescriptorHeap;
    updateData.rtvHeap = rtvHeap->GetHandle();
    updateData.primaryCamera = camera.get<Components::Camera>();
    const auto desiredPrimaryCamera = updateData.primaryCamera;
    updateData.primaryViewID = m_context.primaryViewID;
    updateData.hasPrimaryCamera = true;
    updateData.frameSlot = m_preparationFrameIndex;
    updateData.frameIndex = updateData.frameSlot;
    updateData.frameFenceValue = m_currentFrameFenceValue;
    updateData.frameNumber = m_totalFramesRendered;
    updateData.renderResolution = renderRes;
    updateData.outputResolution = outputRes;
    if (m_imageBasedLighting) updateData.globalPSOFlags |= PSOFlags::PSO_IMAGE_BASED_LIGHTING;
    if (AttachedClusteredLighting()) updateData.globalPSOFlags |= PSOFlags::PSO_CLUSTERED_LIGHTING;
    if (m_screenSpaceReflections || (m_rayTracedReflections && DeviceManager::GetInstance().GetCLodRayTracingSupported()))
        updateData.globalPSOFlags |= PSOFlags::PSO_SCREENSPACE_REFLECTIONS;
    updateData.deltaTime = elapsedSeconds;

    // The executable-frame request owns the logical render snapshot used by
    // transitional packets. It must never reinterpret UpdateContext as the
    // differently-laid-out RenderContext during delayed recording.
    std::optional<basic_telemetry::Scope> snapshotCopyScope;
    static const basic_telemetry::Callsite snapshotCopyCallsite("Renderer::Update::CaptureFrameInputs::SnapshotCopy");
    snapshotCopyScope.emplace(snapshotCopyCallsite);
    auto renderSnapshot = m_context;
    snapshotCopyScope.reset();
    renderSnapshot.publishedRendererState = updateData.publishedRendererState;
    renderSnapshot.publishedManifestLease = updateData.publishedManifestLease;
    renderSnapshot.primaryCamera = updateData.primaryCamera;
    renderSnapshot.primaryViewID = updateData.primaryViewID;
    renderSnapshot.hasPrimaryCamera = updateData.hasPrimaryCamera;
    renderSnapshot.frameSlot = updateData.frameSlot;
    renderSnapshot.frameIndex = renderSnapshot.frameSlot;
    renderSnapshot.swapchainImageIndex = UINT_MAX;
    renderSnapshot.frameFenceValue = updateData.frameFenceValue;
    renderSnapshot.frameNumber = updateData.frameNumber;
    renderSnapshot.renderResolution = updateData.renderResolution;
    renderSnapshot.outputResolution = updateData.outputResolution;
    renderSnapshot.globalPSOFlags = updateData.globalPSOFlags;
    renderSnapshot.outputType = updateData.outputType;
    renderSnapshot.tonemapType = updateData.tonemapType;
    renderSnapshot.lightClusterSize = updateData.lightClusterSize;
    renderSnapshot.lighting = updateData.lighting;
    renderSnapshot.proceduralWind = updateData.proceduralWind;
    renderSnapshot.deltaTime = updateData.deltaTime;
    auto currentViews = std::make_shared<br::render::PreparedViewFamilyState>();
    br::render::PrimaryCameraFrameUpload primaryCameraUpload{};
    if (m_pViewManager) {
        BT_ZONE_SCOPE("Renderer::Update::CaptureFrameInputs::ViewFamily");
        currentViews->revision = m_pViewManager->GetPublicationRevision();
        currentViews->cameraBufferSize = m_pViewManager->GetCameraBufferSize();
        primaryCameraUpload = m_pViewManager->CapturePrimaryCameraUpload(updateData.frameNumber);
        if (auto cameraBuffer = m_pViewManager->ProvideResource(Builtin::CameraBuffer))
            currentViews->retainedResources.push_back(std::move(cameraBuffer));
        const auto appendView = [&](uint64_t viewID) {
            auto* view = m_pViewManager->Get(viewID);
            if (!view) return;
            if (view->gpu.visibilityBuffer && !view->gpu.clodDeepVisibilityHeadPointers) {
                (void)m_pViewManager->EnsureCLodDeepVisibilityHeadPointers(viewID);
                view = m_pViewManager->Get(viewID);
                if (!view) return;
            }
            currentViews->views.push_back({
                .id = view->id,
                .cameraBufferIndex = view->gpu.cameraBufferIndex,
                .primary = view->flags.primaryCamera,
                .shadow = view->flags.shadow,
                .cascade = view->flags.cascaded,
                .lightType = view->lightType,
                .cameraInfo = view->cameraInfo,
                .jitterPixelSpace = view->flags.primaryCamera
                    ? desiredPrimaryCamera.jitterPixelSpace : DirectX::XMFLOAT2{},
                .jitterNDC = view->flags.primaryCamera
                    ? desiredPrimaryCamera.jitterNDC : DirectX::XMFLOAT2{},
                .visibilityBuffer = view->gpu.visibilityBuffer,
                .deepVisibilityHeadPointers = view->gpu.clodDeepVisibilityHeadPointers,
                .linearDepthMap = view->gpu.linearDepthMap,
                .depthHistory = m_depthHistory.Select(view->id, view->gpu.linearDepthMap),
                .depthBufferArrayIndex = view->cameraInfo.depthBufferArrayIndex,
                .virtualShadowPageOffsetX = view->virtualShadowPageOffsetX,
                .virtualShadowPageOffsetY = view->virtualShadowPageOffsetY,
            });
            if (view->gpu.visibilityBuffer)
                currentViews->retainedResources.push_back(view->gpu.visibilityBuffer);
            if (view->gpu.clodDeepVisibilityHeadPointers)
                currentViews->retainedResources.push_back(view->gpu.clodDeepVisibilityHeadPointers);
            if (view->gpu.linearDepthMap)
                currentViews->retainedResources.push_back(view->gpu.linearDepthMap);
        };
        // Primary is a structural invariant: every frame snapshot starts with it.
        appendView(updateData.primaryViewID);
        m_pViewManager->ForEachView([&](uint64_t viewID) {
            if (viewID != updateData.primaryViewID) appendView(viewID);
        });
        currentViews->resourceLayoutRevision = m_pViewManager->GetResourceLayoutRevision();
        if (currentViews->views.empty() || !currentViews->views.front().primary ||
            currentViews->views.front().cameraBufferIndex != 0) {
            throw std::logic_error("Accepted frame is missing primary view slot zero");
        }
    }
    updateData.viewFamily = currentViews;
    renderSnapshot.viewFamily = currentViews;
    const auto& desiredCameraPosition = desiredPrimaryCamera.info.positionWorldSpace;
    BT_PLOT("SARP.Camera.Desired.X", static_cast<int64_t>(desiredCameraPosition.x));
    BT_PLOT("SARP.Camera.Desired.Y", static_cast<int64_t>(desiredCameraPosition.y));
    BT_PLOT("SARP.Camera.Desired.Z", static_cast<int64_t>(desiredCameraPosition.z));
    BT_PLOT("SARP.Camera.CapturedRevision", static_cast<int64_t>(primaryCameraUpload.revision));
    static const std::filesystem::path cameraTelemetryPath = [] {
        wchar_t* value = nullptr;
        size_t length = 0;
        _wdupenv_s(&value, &length, L"SARP_CAMERA_TELEMETRY_PATH");
        std::filesystem::path result = value && value[0] ? value : L"";
        std::free(value);
        return result;
    }();
    if (!cameraTelemetryPath.empty()) {
        BT_ZONE_SCOPE("Renderer::Update::CaptureFrameInputs::CameraTelemetryFile");
        std::error_code fileError;
        if (cameraTelemetryPath.has_parent_path())
            std::filesystem::create_directories(cameraTelemetryPath.parent_path(), fileError);
        const bool writeHeader = !std::filesystem::exists(cameraTelemetryPath, fileError) ||
            std::filesystem::file_size(cameraTelemetryPath, fileError) == 0u;
        std::ofstream output(cameraTelemetryPath, std::ios::app);
        if (writeHeader) {
            output << "frame,dt,forward,backward,left,right,up,down,pitch,yaw,camera_revision,x,y,z\n";
        }
        output << m_totalFramesRendered << ',' << elapsedSeconds << ','
            << cameraTelemetryMovement.forwardMagnitude << ',' << cameraTelemetryMovement.backwardMagnitude << ','
            << cameraTelemetryMovement.leftMagnitude << ',' << cameraTelemetryMovement.rightMagnitude << ','
            << cameraTelemetryMovement.upMagnitude << ',' << cameraTelemetryMovement.downMagnitude << ','
            << cameraTelemetryPitch << ',' << cameraTelemetryYaw << ',' << primaryCameraUpload.revision << ','
            << desiredCameraPosition.x << ',' << desiredCameraPosition.y << ',' << desiredCameraPosition.z << '\n';
    }
    basic_telemetry::SetGauge("SARP.FrameInputs.ViewFamily.ViewCount",
        static_cast<std::int64_t>(renderSnapshot.Views().size()));
	const auto publishedObjects = updateData.publishedRendererState
		? updateData.publishedRendererState->drawRecords.payload
			.Get<br::render::PublishedObjectBufferState>()
		: nullptr;
	if (publishedObjects) {
		basic_telemetry::AddCounter("SARP.FrameInputs.PublishedObjectSelection");
		basic_telemetry::SetGauge("SARP.FrameInputs.ObjectSnapshot.PlacementCount",
			publishedObjects->placementRecords
				? static_cast<std::int64_t>(publishedObjects->placementRecords->size()) : 0);
		basic_telemetry::SetGauge("SARP.FrameInputs.ObjectSnapshot.ActivePlacementCount",
			publishedObjects->activePlacementEntries
				? static_cast<std::int64_t>(publishedObjects->activePlacementEntries->size()) : 0);
	}
	const auto publishedStaticScene = updateData.publishedRendererState
		? updateData.publishedRendererState->geometry.payload
			.Get<br::render::PublishedStaticSceneState>()
		: nullptr;
	if (publishedStaticScene) {
		basic_telemetry::SetGauge("SARP.FrameInputs.StaticScene.DesiredPlacements",
			static_cast<std::int64_t>(publishedStaticScene->desiredPlacementCount));
		basic_telemetry::SetGauge("SARP.FrameInputs.StaticScene.PublishedPlacements",
			static_cast<std::int64_t>(publishedStaticScene->publishedPlacementCount));
		basic_telemetry::SetGauge("SARP.FrameInputs.StaticScene.MaterializedPlacements",
			static_cast<std::int64_t>(publishedStaticScene->materializedPlacementCount));
		basic_telemetry::SetGauge("SARP.FrameInputs.StaticScene.GeometryRevision",
			static_cast<std::int64_t>(updateData.publishedRendererState->geometry.revision));
		basic_telemetry::SetGauge("SARP.FrameInputs.StaticScene.ManifestEpoch",
			static_cast<std::int64_t>(updateData.publishedRendererState->epoch));
	}
    renderSnapshot.preparedRasterBucketCount = updateData.preparedRasterBucketCount;
    renderSnapshot.preparedRasterBucketFlags = updateData.preparedRasterBucketFlags;

    // Frame-input artifacts are posted, never submitted: the owner thread
    // does not enter the state-graph mutex. Buffer snapshots precede the
    // fragment intents that reference them by revision.
    std::vector<br::render::ArtifactIntent> frameIntents;
    std::shared_ptr<br::render::LightTableBuildInput> desiredLights;
    if (m_pLightManager) {
        BT_ZONE_SCOPE("Renderer::Update::LocalShadowSelection");
        // Stochastic lighting shadows spot and point lights by ray, so none of them get shadow map faces.
        m_pLightManager->UpdateLocalShadows(!StochasticLightingActive());
    }
    if (m_pLightManager && m_rendererStateRequests) {
        BT_ZONE_SCOPE("Renderer::Update::CaptureFrameInputs::LightTables");
        const auto lightSourceRevision = (std::max<std::uint64_t>)(
            m_pLightManager->GetPublicationRevision(), 1u);
        const auto lightViewRevision = std::uint64_t{0};
        const auto uploads = currentRenderGraph ? m_orgRuntime->Uploads() : nullptr;
        const bool lightsFailed = m_lightTableRetry->Due(*m_rendererStateRequests,
            { { br::render::ArtifactKind::LightTable, 0, 0 }, m_lightArtifactRevision, 0 },
            updateData.publishedRendererState ? updateData.publishedRendererState->lights.revision : 0u, "Light table");
        // Tables posted before there was a graph have no buffers: they are posted again with the first one.
        if (lightSourceRevision != m_lastLightSourceRevision ||
            lightViewRevision != m_lastLightViewFamilyRevision || (uploads && !m_lightTablesUploaded) || lightsFailed) {
            m_lightTablesUploaded = static_cast<bool>(uploads);
            ++m_lightArtifactRevision;
            m_lastLightSourceRevision = lightSourceRevision;
            m_lastLightViewFamilyRevision = lightViewRevision;
            desiredLights = std::make_shared<br::render::LightTableBuildInput>();
        desiredLights->revision = m_lightArtifactRevision;
        static_cast<br::render::FrameLights&>(*desiredLights) = m_pLightManager->GetFrameLights();
        desiredLights->tableImages = m_pLightManager->CaptureTableImages();
        auto& lightWorld = RendererECSManager::GetInstance().GetWorld();
        auto directionalLights = lightWorld.query_builder<const Components::Light,
            const Components::LightViewInfo>().build();
        directionalLights.each([&](flecs::entity, const Components::Light& light,
            const Components::LightViewInfo& viewInfo) {
            if (!light.lightInfo.shadowCaster || light.type != Components::LightType::Directional) return;
            br::render::PublishedDirectionalShadowLight shadow{};
            shadow.direction = m_pLightManager->GetShadowDirection(viewInfo.lightBufferIndex, light.lightInfo);
            shadow.viewIDs = viewInfo.viewIDs;
            desiredLights->directionalShadows.push_back(std::move(shadow));
        });
        desiredLights->localShadows = m_pLightManager->CaptureLocalShadows();
        for (const auto& key : m_pLightManager->GetSupportedKeys()) {
            if (auto resource = m_pLightManager->ProvideResource(key))
                desiredLights->retainedResources.push_back(std::move(resource));
        }
        std::vector<br::render::ArtifactRequirement> lightRequirements;
        if (uploads) {
            const std::array<std::uint32_t, br::render::LightTableFamilyCount> strides{
                sizeof(LightInfo), sizeof(std::uint32_t), sizeof(std::uint32_t) };
            for (std::size_t i = 0; i < desiredLights->tableImages.size() && i < strides.size(); ++i) {
                const auto& image = desiredLights->tableImages[i];
                const auto count = image ? image->size() / strides[i] : 0;
                // An unchanged table keeps its version, and one that failed would fail this root too.
                m_lightTableFamilies[i]->RetireFailed(*m_rendererStateRequests);
                const auto version = m_lightTableFamilies[i]->PostContentSnapshot(
                    *m_rendererStateRequests, uploads,
                    image ? std::span<const std::byte>(*image) : std::span<const std::byte>{},
                    count, (std::max<std::uint64_t>)(count, 1));
                if (version.revision != 0) lightRequirements.push_back(br::render::Exact(version));
            }
        }
        frameIntents.push_back({
            { br::render::ArtifactKind::LightTable, 0, 0 }, desiredLights->revision,
            std::move(lightRequirements),
            br::render::ArtifactPayload::Make<br::render::LightTableBuildInput>(desiredLights),
            desiredLights->revision });
        }
    }
    auto selectedLights = updateData.publishedRendererState
        ? updateData.publishedRendererState->lights.payload.Get<br::render::PublishedLightTableState>()
        : nullptr;
    if (selectedLights) {
        basic_telemetry::AddCounter("SARP.FrameInputs.PublishedLightTableSelection");
    }
    updateData.lightTables = selectedLights;
    renderSnapshot.lightTables = selectedLights;

    // Snapshot active skeleton membership and immutable base-skeleton data into
    // the state graph. Accepted frames can now outlive later manager mutations.
    std::shared_ptr<br::render::PoseStateBuildInput> desiredPoses;
    if (m_pSkeletonManager && m_rendererStateRequests) {
        BT_ZONE_SCOPE("Renderer::Update::CaptureFrameInputs::PoseState");
        // Never 0, and another number for the first instance than for none: a scene with one skeleton kept the empty state.
        const std::uint64_t poseSourceRevision = m_pSkeletonManager->GetActiveInstanceRevision() + 1u;
        const bool posesFailed = m_poseStateRetry->Due(*m_rendererStateRequests,
            { { br::render::ArtifactKind::PoseState, 0, 0 }, m_poseStateRevision, 0 },
            updateData.publishedRendererState ? updateData.publishedRendererState->poses.revision : 0u, "Pose state");
        if (poseSourceRevision != m_lastPoseSourceRevision || posesFailed) {
        m_lastPoseSourceRevision = poseSourceRevision;
        if (posesFailed) ++m_failedPoseStates;
        m_poseStateRevision = poseSourceRevision + m_failedPoseStates;
        desiredPoses = std::make_shared<br::render::PoseStateBuildInput>();
        desiredPoses->activeInstanceRevision = poseSourceRevision;
        // The inverse-bind table is the only pose table with a versioned
        // consumer; it is captured from the buffer's journal (no CPU copy, no
        // hash) and posted. The frame-written palettes are graph resources.
        std::vector<br::render::ArtifactRequirement> poseRequirements;
        if (auto uploads = currentRenderGraph ? m_orgRuntime->Uploads() : nullptr) {
            auto capture = m_pSkeletonManager->CaptureInverseBindGraphState();
            const auto revision = capture.writeSequence;
            m_poseTableFamilies[0]->RetireFailed(*m_rendererStateRequests);
            const auto version = m_poseTableFamilies[0]->PostCapture(
                *m_rendererStateRequests, uploads, revision, std::move(capture));
            if (version.revision != 0) poseRequirements.push_back(br::render::Exact(version));
        }
        for (const auto& instance : m_pSkeletonManager->GetActiveInstanceViews()) {
            if (!instance.baseSkeleton) continue;
            desiredPoses->activeInstances.push_back({
                .baseSkeleton = instance.baseSkeleton,
                .instanceSlot = instance.instanceSlot,
                .transformOffsetMatrices = instance.transformOffsetMatrices,
                .inverseSkinOffsetMatrices = instance.inverseSkinOffsetMatrices,
                .boneCount = instance.boneCount,
            });
        }
        for (const auto& key : m_pSkeletonManager->GetSupportedKeys()) {
            if (auto resource = m_pSkeletonManager->ProvideResource(key))
                desiredPoses->retainedResources.push_back(std::move(resource));
        }
        frameIntents.push_back({
            { br::render::ArtifactKind::PoseState, 0, 0 }, m_poseStateRevision,
            std::move(poseRequirements),
            br::render::ArtifactPayload::Make<br::render::PoseStateBuildInput>(desiredPoses),
            m_poseStateRevision });
        }
    }
    if (!frameIntents.empty() && m_rendererStateRequests) {
        m_rendererStateRequests->PostLatestBatch(std::move(frameIntents));
    }
    auto selectedPoses = updateData.publishedRendererState
        ? updateData.publishedRendererState->poses.payload.Get<br::render::PublishedPoseState>()
        : nullptr;
    if (selectedPoses) {
        basic_telemetry::AddCounter("SARP.FrameInputs.PublishedPoseSelection");
    }
    updateData.poses = selectedPoses;
    renderSnapshot.poses = std::move(selectedPoses);
    captureFrameInputsScope.reset();
    runCapturedStage("PublishDeferredBackingResizesLate", []() {
        BT_ZONE_SCOPE("Renderer::Update::PublishDeferredBackingResizesLate");
        (void)org::PublishReadyDeferredBackingResizes(false);
    });

    runCapturedStage("FlushUploadPolicies", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::FlushUploadPolicies");
        org::runtime::FlushUploadPolicies();
    });

    runCapturedStage("CommitGpuVisibleSnapshots", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::CommitGpuVisibleSnapshots");
        if (m_pMaterialManager) {
			m_pMaterialManager->ScheduleGpuVisibleSnapshotCommit();
        }
		if (m_pObjectManager) {
			m_pObjectManager->ScheduleDesiredBufferStatePublish();
		}
        if (m_pIndirectCommandBufferManager && m_pObjectManager) {
			m_pIndirectCommandBufferManager->PublishDesiredState(
				m_pObjectManager->DesiredBufferStateRequirement(),
				m_pObjectManager->GetResidentInstanceDrawRecordCount(),
				m_context.publishedRendererState);
        }
    });

    // The modules' publications once anything was posted: no frame binds a module's fallback in place of posted contents.
    const bool modulesReady = !m_modulePublications || m_modulePublications->Ready(updateData.publishedRendererState.get());
    const bool publicationsReady = publishedMaterialState
        && updateData.lightTables && updateData.poses && modulesReady;
    if (!publicationsReady) {
        static auto lastBackpressureLog = std::chrono::steady_clock::time_point{};
        if (const auto now = std::chrono::steady_clock::now(); now - lastBackpressureLog > std::chrono::seconds(2)) {
            lastBackpressureLog = now;
            spdlog::info("Renderer: frame waits for publications: material={} lights={} poses={} modules={}",
                static_cast<bool>(publishedMaterialState), static_cast<bool>(updateData.lightTables), static_cast<bool>(updateData.poses),
                modulesReady);
            // A root that never publishes stops every frame (the start stalls, M5 step 8, M7 step 8, M8 step 3): after 5 s,
            // say where each missing root waits.
            static auto publicationWaitSince = std::chrono::steady_clock::time_point{};
            if (publicationWaitSince == std::chrono::steady_clock::time_point{}) {
                publicationWaitSince = now;
            } else if (now - publicationWaitSince > std::chrono::seconds(5) && m_rendererStateRequests) {
                const std::pair<const char*, br::render::ArtifactKind> roots[] = {
                    { "material table", br::render::ArtifactKind::MaterialTable },
                    { "light table", br::render::ArtifactKind::LightTable },
                    { "pose state", br::render::ArtifactKind::PoseState } };
                const bool published[] = { static_cast<bool>(publishedMaterialState), static_cast<bool>(updateData.lightTables),
                    static_cast<bool>(updateData.poses) };
                for (std::size_t root = 0; root < std::size(roots); ++root) {
                    if (published[root]) continue;
                    const auto [name, kind] = roots[root];
                    const auto diagnostic = m_rendererStateRequests->Diagnose({ kind, 0, 0 });
                    spdlog::warn("Renderer: the {} root is not published: desiredRevision={} revision={} readiness={} "
                        "stateAge={} ms blockers={} error='{}' chain='{}'", name,
                        diagnostic.desiredRevision, diagnostic.artifact.revision, static_cast<unsigned>(diagnostic.artifact.readiness),
                        diagnostic.stateAge.count() / 1000, diagnostic.blockers.size(), diagnostic.error, diagnostic.blockerChain);
                    for (const auto& blocker : diagnostic.blockers) {
                        const auto current = m_rendererStateRequests->Diagnose(blocker.key);
                        spdlog::warn("Renderer: {} root blocker kind={} primary={} variant={} requiredRevision={} "
                            "requiredReadiness={} currentRevision={} currentReadiness={} desiredRevision={} error='{}' chain='{}'", name,
                            static_cast<unsigned>(blocker.key.kind), blocker.key.primaryID, blocker.key.variantID, blocker.minimumRevision,
                            static_cast<unsigned>(blocker.requiredReadiness), current.artifact.revision,
                            static_cast<unsigned>(current.artifact.readiness), current.desiredRevision, current.error, current.blockerChain);
                    }
                }
                spdlog::warn("Renderer: publication state: {}", m_rendererStateRequests->DescribePublication());
                if (!publishedMaterialState && m_pMaterialManager)
                    spdlog::warn("Renderer: material table: {}", m_pMaterialManager->DescribeSnapshotCommit());
            }
        }
        m_frameInputs.reset();
        // The publications may wait for uploads only a frame's upload pass submits: submit them without the frame.
        SubmitUploadsWithoutFrame();
        // Wait for a preparation instead of returning to the next Update at once: each Update posts new light and pose
        // intents, so a spinning render thread made a manifest and a patch every 0.2 ms and flooded the publisher (M8 step 3).
        if (m_rendererStatePublisher) m_rendererStatePublisher->WaitForPreparation(std::chrono::milliseconds(2));
        basic_telemetry::AddCounter("SARP.FrameInputs.PublicationAdmissionBackpressure");
        basic_telemetry::SetGauge("SARP.FrameInputs.PublicationAdmissionReady", 0);
        return;
    }
    basic_telemetry::SetGauge("SARP.FrameInputs.PublicationAdmissionReady", 1);
    renderSnapshot.uiDrawData = Menu::GetInstance().PrepareDrawData(renderSnapshot);
    auto immutableUpdate = std::make_shared<const UpdateContext>(updateData);
    m_lastFrameUpdate = immutableUpdate;
    m_frameInputs = std::make_shared<const br::render::RendererFrameInputs>(
        std::move(immutableUpdate),
        std::make_shared<const RenderContext>(std::move(renderSnapshot)),
        primaryCameraUpload);
    m_lastFrameRender = m_frameInputs->Render();
    m_syncedTransformsDrawn = true;

    org::UpdateExecutionContext context{};
    context.resolverCaptureContext = std::make_shared<const org::ResolverCaptureContext>(m_context.publishedManifestLease,
        m_context.publishedRendererState ? m_context.publishedRendererState->bindingBundle : nullptr);
    context.frameIndex = m_preparationFrameIndex;
    context.preparationSlot = m_preparationFrameIndex;
    context.frameFenceValue = m_currentFrameFenceValue;
    context.deltaTime = elapsedSeconds;
    context.hostData = m_frameInputs.get();
    context.ownedHostData = m_frameInputs;
    context.beforeCompileFrame = [this]() {
        BT_ZONE_SCOPE("Renderer::Update::TerrainRvtTelemetry");
        MaybeRequestTerrainRvtTelemetry();
        // Opt-in, bounded camera-buffer stream. At most one capture may be in
        // flight, which preserves request/completion ordering and avoids
        // retaining an unbounded readback tail during shutdown.
        struct CameraReadbackStreamState {
            std::atomic_bool inFlight{ false };
            std::atomic_uint64_t completionSequence{ 0 };
            std::mutex outputMutex;
        };
        static auto cameraReadbackState = std::make_shared<CameraReadbackStreamState>();
        static const std::filesystem::path cameraReadbackPath = [] {
            wchar_t* value = nullptr;
            size_t length = 0;
            _wdupenv_s(&value, &length, L"SARP_CAMERA_READBACK_PATH");
            std::filesystem::path result = value && value[0] ? value : L"";
            std::free(value);
            return result;
        }();
        if (!cameraReadbackPath.empty() && currentRenderGraph && m_frameInputs &&
            !cameraReadbackState->inFlight.exchange(true, std::memory_order_acq_rel)) {
            const auto renderInputs = m_frameInputs->Render();
            const auto views = renderInputs ? renderInputs->viewFamily : nullptr;
            const auto primary = views ? std::find_if(views->views.begin(), views->views.end(),
                [](const auto& view) { return view.primary; }) : decltype(views->views.begin()){};
            const auto cameraResource = m_pViewManager ? m_pViewManager->GetCameraBuffer() : nullptr;
            if (cameraResource && views && primary != views->views.end()) {
                if (auto* service = m_readbackCaptures.get()) {
                    const auto requestFrame = m_totalFramesRendered;
                    const auto cameraRevision = m_frameInputs->PrimaryCameraUpload().revision;
                    const auto expected = primary->cameraInfo;
                    try {
                        service->RequestReadbackCaptureAfterGraph(
                            cameraResource.get(), org::RangeSpec{},
                            [state = cameraReadbackState, path = cameraReadbackPath, requestFrame,
                                cameraRevision, expected](br::ReadbackCaptureResult&& result) {
                            CameraInfo camera{};
                            if (result.data.size() >= sizeof(camera))
                                std::memcpy(&camera, result.data.data(), sizeof(camera));
                            const auto expectedPreviousInverse = DirectX::XMMatrixInverse(nullptr, expected.prevView);
                            const auto gpuPreviousInverse = DirectX::XMMatrixInverse(nullptr, camera.prevView);
                            const auto completion = state->completionSequence.fetch_add(1,
                                std::memory_order_relaxed) + 1u;
                            {
                                std::scoped_lock lock(state->outputMutex);
                                std::error_code fileError;
                                if (path.has_parent_path())
                                    std::filesystem::create_directories(path.parent_path(), fileError);
                                const bool writeHeader = !std::filesystem::exists(path, fileError) ||
                                    std::filesystem::file_size(path, fileError) == 0u;
                                std::ofstream output(path, std::ios::app);
                                if (writeHeader) {
                                    output << "completion,request_frame,camera_revision,bytes,cpu_x,cpu_y,cpu_z,cpu_prev_x,cpu_prev_y,cpu_prev_z,gpu_x,gpu_y,gpu_z,gpu_prev_x,gpu_prev_y,gpu_prev_z\n";
                                }
                                output << completion << ',' << requestFrame << ',' << cameraRevision << ','
                                    << result.data.size() << ','
                                    << expected.positionWorldSpace.x << ',' << expected.positionWorldSpace.y << ','
                                    << expected.positionWorldSpace.z << ','
                                    << DirectX::XMVectorGetX(expectedPreviousInverse.r[3]) << ','
                                    << DirectX::XMVectorGetY(expectedPreviousInverse.r[3]) << ','
                                    << DirectX::XMVectorGetZ(expectedPreviousInverse.r[3]) << ','
                                    << camera.positionWorldSpace.x << ',' << camera.positionWorldSpace.y << ','
                                    << camera.positionWorldSpace.z << ','
                                    << DirectX::XMVectorGetX(gpuPreviousInverse.r[3]) << ','
                                    << DirectX::XMVectorGetY(gpuPreviousInverse.r[3]) << ','
                                    << DirectX::XMVectorGetZ(gpuPreviousInverse.r[3]) << '\n';
                            }
                                if (result.data.size() < sizeof(camera) ||
                                    std::memcmp(&camera, &expected, sizeof(camera)) != 0)
                                    basic_telemetry::AddCounter("SARP.Camera.Upload.ReadbackMismatch");
                                state->inFlight.store(false, std::memory_order_release);
                            });
                    } catch (...) {
                        cameraReadbackState->inFlight.store(false, std::memory_order_release);
                        throw;
                    }
                } else {
                    cameraReadbackState->inFlight.store(false, std::memory_order_release);
                }
            } else {
                cameraReadbackState->inFlight.store(false, std::memory_order_release);
            }
        }
        // Opt-in, one-frame GPU work snapshot. Capture producers as well as their
        // indirect consumers so visual failures can be localized without GPU printf.
        static const uint64_t diagnosticCaptureFrame = [] {
            char* value = nullptr;
            size_t length = 0;
            _dupenv_s(&value, &length, "SARP_GPU_WORK_READBACK_FRAME");
            const uint64_t frame = value ? std::strtoull(value, nullptr, 10) : 120u;
            std::free(value);
            return frame;
        }();
        static bool gpuWorkReadbackRequested = false;
        if (!gpuWorkReadbackRequested && m_totalFramesRendered >= diagnosticCaptureFrame && currentRenderGraph) {
            wchar_t* value = nullptr;
            size_t length = 0;
            _wdupenv_s(&value, &length, L"SARP_GPU_WORK_READBACK_DIR");
            if (value && value[0]) {
                const std::filesystem::path directory(value);
                std::filesystem::create_directories(directory);
                if (auto* service = m_readbackCaptures.get()) {
                    gpuWorkReadbackRequested = true;
                    const auto captureResource = [&](const char* label, const char* anchor,
                        std::shared_ptr<org::Resource> resource,
                        std::shared_ptr<const br::render::PublishedGpuBufferVersion> version = {}) {
                        if (!resource) return;
                        // DynamicResource is a mutable indirection used by the
                        // frame graph for slot rotation. Capture the backing
                        // resource selected at acceptance time so an async
                        // frame cannot observe a later slot's contents.
                        if (auto* dynamic = dynamic_cast<org::DynamicResource*>(resource.get())) {
                            if (auto backing = dynamic->GetResource()) resource = std::move(backing);
                        }
                        const auto frame = m_totalFramesRendered;
                        const auto published = m_context.publishedRendererState;
                        const auto drawRecordsRevision = published ? published->drawRecords.revision : 0u;
                        const auto indirectRevision = published ? published->indirectWorkloads.revision : 0u;
                        const auto desiredDrawRecordsRevision = m_pObjectManager
                            ? m_pObjectManager->DesiredBufferStateRequirement()
                                .transform([](const auto& requirement) { return requirement.minimumRevision; })
                                .value_or(0u)
                            : 0u;
                        const auto indirectState = published
                            ? published->indirectWorkloads.payload.Get<br::render::PublishedIndirectState>()
                            : nullptr;
                        const auto indirectDrawRecordsRevision = indirectState
                            ? indirectState->drawRecordsRoot.revision : 0u;
                        const auto path = directory / (std::string(label) + ".bin");
                        service->RequestReadbackCapture(anchor, resource.get(), org::RangeSpec{},
                            [path, frame, drawRecordsRevision, indirectRevision,
                                desiredDrawRecordsRevision, indirectDrawRecordsRevision,
                                version = std::move(version)](br::ReadbackCaptureResult&& result) {
                                std::ofstream output(path, std::ios::binary | std::ios::trunc);
                                output.write(reinterpret_cast<const char*>(result.data.data()),
                                    static_cast<std::streamsize>(result.data.size()));
                                auto metadataPath = path;
                                metadataPath += L".meta.txt";
                                std::ofstream metadata(metadataPath);
                                metadata << "frame=" << frame << '\n'
                                    << "draw_records_revision=" << drawRecordsRevision << '\n'
                                    << "desired_draw_records_revision=" << desiredDrawRecordsRevision << '\n'
                                    << "indirect_revision=" << indirectRevision << '\n'
                                    << "indirect_draw_records_revision=" << indirectDrawRecordsRevision << '\n'
                                    << "resource=" << result.desc.resourceId << '\n'
                                    << "format=" << static_cast<uint32_t>(result.format) << '\n'
                                    << "width=" << result.width << '\n'
                                    << "height=" << result.height << '\n'
                                    << "bytes=" << result.data.size() << '\n';
                                if (version) metadata
                                    << "buffer_revision=" << version->revision << '\n'
                                    << "write_sequence=" << version->writeSequence << '\n'
                                    << "element_count=" << version->elementCount << '\n'
                                    << "capacity=" << version->capacity << '\n'
                                    << "element_stride=" << version->elementStride << '\n'
                                    << "content_version=" << version->contentVersion << '\n'
                                    << "content_epoch=" << version->contentEpoch << '\n'
                                    << "backing_epoch=" << version->backingEpoch << '\n'
                                    << "backing_generation=" << (version->lease
                                        ? version->lease->generation : 0u) << '\n';
                                if (!result.layouts.empty()) metadata
                                    << "offset=" << result.layouts.front().offset << '\n'
                                    << "row_pitch=" << result.layouts.front().rowPitch << '\n';
                            });
                    };
                    const auto capture = [&](const char* label, const char* anchor, org::ResourceIdentifier id) {
                        captureResource(label, anchor, currentRenderGraph->RequestCurrentResource(id, true));
                    };
                    // Preserve the visibility target at the two phase-1 producer
                    // boundaries as well as at its first material consumer.  The
                    // fixed benchmark camera expects phase 1 to cover the scene;
                    // shader invocation counts alone did not catch descriptor-table
                    // mismatches that discarded almost every raster write.
                    capture("visibility-after-phase1-hw", "CLodOpaque::RasterizeClustersPass1",
                        Builtin::PrimaryCamera::VisibilityTexture);
                    capture("visibility-after-phase1-sw", "CLodOpaque::SoftwareRasterizeClustersPass1",
                        Builtin::PrimaryCamera::VisibilityTexture);
                    capture("visibility", "MaterialHistogramPass", Builtin::PrimaryCamera::VisibilityTexture);
                    capture("material-counts", "BuildMaterialIndirectCommandBufferPass", org::materials::evaluation::res::PixelCounts);
                    capture("material-offsets", "BuildMaterialIndirectCommandBufferPass", org::materials::evaluation::res::Offsets);
                    capture("material-args", "BuildMaterialIndirectCommandBufferPass", org::materials::evaluation::res::Commands);
                    capture("pixel-list", "BuildPixelListPass", org::materials::evaluation::res::PixelList);
                    // Per material, the pixels the list wrote; equal to material-counts when both passes classify alike.
                    capture("material-cursors", "BuildPixelListPass", org::materials::evaluation::res::WriteCursors);
                    capture("surface-identity", "EvaluateMaterialGroupsPass", Builtin::Surface::Identity);
                    capture("surface-normal-roughness", "EvaluateMaterialGroupsPass", Builtin::Surface::NormalRoughness);
                    capture("surface-base-color", "EvaluateMaterialGroupsPass", Builtin::Surface::BaseColorOpacity);
                    // Publication audit: retain the exact object buffer backing
                    // selected for this graph generation alongside visibility.
                    // Its byte count and resource id are written by the
                    // readback service, allowing CPU publication cuts to be
                    // compared with the GPU-consumed object data.
                    if (const auto published = m_context.publishedRendererState) {
                        if (const auto objects = published->drawRecords.payload
                                .Get<br::render::PublishedObjectBufferState>()) {
                            const auto capturePublishedObjectVersion = [&](const char* label,
                                std::uint64_t variant) {
                                const auto version = objects->FindVersion(variant);
                                captureResource(label, "CLodOpaque::RasterizeClustersPass1",
                                    version ? version->resource : nullptr, version);
                            };
                            // Capture the immutable resources selected by the
                            // accepted manifest.  The manager-facing logical
                            // resources can point at a newer backing by the
                            // time this async frame reaches the readback pass.
                            capturePublishedObjectVersion("published-per-object",
                                br::render::kObjectPerObjectVariant);
                            capturePublishedObjectVersion("published-instance-transforms",
                                br::render::kObjectInstanceTransformVariant);
                            capturePublishedObjectVersion("published-draw-records",
                                br::render::kObjectDrawRecordVariant);
                        }
                        if (const auto indirect = published->indirectWorkloads.payload
                                .Get<br::render::PublishedIndirectState>()) {
                            captureResource("published-visibility-generations",
                                "CLodOpaque::RasterizeClustersPass1", indirect->visibilityGenerations);
                            std::unordered_set<std::uint64_t> capturedActiveResources;
                            std::unordered_set<std::uint64_t> capturedArgumentResources;
                            for (std::size_t workloadIndex = 0;
                                workloadIndex < indirect->workloads.size(); ++workloadIndex) {
                                const auto& workload = indirect->workloads[workloadIndex];
                                // Multiple views commonly retain the same
                                // immutable buffer version.  Read each backing
                                // once; its label still records the retained
                                // revision and advertised element count.
                                const auto label = std::format("published-active-draw-{}-rev-{}-count-{}",
                                    workloadIndex, workload.activeListRevision, workload.count);
                                if (workload.activeDrawList && capturedActiveResources.insert(
                                        workload.activeDrawList->GetGlobalResourceID()).second) {
                                    captureResource(label.c_str(), "CLodOpaque::RasterizeClustersPass1",
                                        workload.activeDrawList);
                                }
                                const auto argsLabel = std::format(
                                    "published-indirect-args-{}-active-rev-{}-count-{}",
                                    workloadIndex, workload.activeListRevision, workload.count);
                                if (workload.indirectArguments && capturedArgumentResources.insert(
                                        workload.indirectArguments->GetGlobalResourceID()).second) {
                                    captureResource(argsLabel.c_str(), "CLodOpaque::RasterizeClustersPass1",
                                        workload.indirectArguments);
                                }
                            }
                        }
                    }
                }
            }
            std::free(value);
        }
        static bool colorOutputReadbackRequested = false;
        if (!colorOutputReadbackRequested && m_totalFramesRendered >= diagnosticCaptureFrame &&
            currentRenderGraph && m_dynamicPresentationColor) {
            wchar_t* outputPath = nullptr;
            size_t outputPathLength = 0;
            if (_wdupenv_s(
                    &outputPath,
                    &outputPathLength,
                    L"SARP_COLOR_OUTPUT_READBACK_PATH") == 0 &&
                outputPath != nullptr && outputPath[0] != L'\0') {
                const std::filesystem::path path(outputPath);
                std::free(outputPath);
                outputPath = nullptr;
                // The slot's texture the frame writes, not the slot-rotating indirection (a readback of a DynamicResource
                // copies nothing).
                auto presentationColor = m_dynamicPresentationColor->GetResource();
                if (auto* readbackService = m_readbackCaptures.get(); readbackService && presentationColor) {
                    colorOutputReadbackRequested = true;
                    readbackService->RequestReadbackCaptureAfterGraph(
                        presentationColor.get(),
                        org::RangeSpec{},
                        [path](br::ReadbackCaptureResult&& result) {
                            BT_ZONE_SCOPE("Renderer::ColorOutputReadback::Analyze");
                            std::ofstream output(path, std::ios::binary | std::ios::trunc);
                            if (output && !result.data.empty()) {
                                output.write(
                                    reinterpret_cast<const char*>(result.data.data()),
                                    static_cast<std::streamsize>(result.data.size()));
                            }

                            std::uint64_t whitePixels = 0;
                            std::uint64_t opaquePixels = 0;
                            std::uint64_t allWhiteTiles = 0;
                            constexpr std::uint32_t tileSize = 16;
                            if (!result.layouts.empty() && result.width && result.height) {
                                const auto& layout = result.layouts.front();
                                const auto rowPitch = static_cast<std::size_t>(layout.rowPitch);
                                const auto baseOffset = static_cast<std::size_t>(layout.offset);
                                if (rowPitch >= static_cast<std::size_t>(result.width) * 4u &&
                                    baseOffset + rowPitch * result.height <= result.data.size()) {
                                    for (std::uint32_t y = 0; y < result.height; ++y) {
                                        const auto* row = result.data.data() + baseOffset + rowPitch * y;
                                        for (std::uint32_t x = 0; x < result.width; ++x) {
                                            const auto* pixel = row + static_cast<std::size_t>(x) * 4u;
                                            const bool white = std::to_integer<std::uint8_t>(pixel[0]) >= 250u &&
                                                std::to_integer<std::uint8_t>(pixel[1]) >= 250u &&
                                                std::to_integer<std::uint8_t>(pixel[2]) >= 250u;
                                            whitePixels += white ? 1u : 0u;
                                            opaquePixels += std::to_integer<std::uint8_t>(pixel[3]) >= 250u ? 1u : 0u;
                                        }
                                    }
                                    for (std::uint32_t y = 0; y + tileSize <= result.height; y += tileSize) {
                                        for (std::uint32_t x = 0; x + tileSize <= result.width; x += tileSize) {
                                            bool allWhite = true;
                                            for (std::uint32_t tileY = 0; tileY < tileSize && allWhite; ++tileY) {
                                                const auto* row = result.data.data() + baseOffset +
                                                    rowPitch * (y + tileY) + static_cast<std::size_t>(x) * 4u;
                                                for (std::uint32_t tileX = 0; tileX < tileSize; ++tileX) {
                                                    const auto* pixel = row + static_cast<std::size_t>(tileX) * 4u;
                                                    if (std::to_integer<std::uint8_t>(pixel[0]) < 250u ||
                                                        std::to_integer<std::uint8_t>(pixel[1]) < 250u ||
                                                        std::to_integer<std::uint8_t>(pixel[2]) < 250u) {
                                                        allWhite = false;
                                                        break;
                                                    }
                                                }
                                            }
                                            allWhiteTiles += allWhite ? 1u : 0u;
                                        }
                                    }
                                }
                            }
                            BT_PLOT("Renderer.ColorOutputReadback.WhitePixels", static_cast<int64_t>(whitePixels));
                            BT_PLOT("Renderer.ColorOutputReadback.AllWhite16x16Tiles", static_cast<int64_t>(allWhiteTiles));
                            BT_PLOT("Renderer.ColorOutputReadback.Bytes", static_cast<int64_t>(result.data.size()));

                            auto metadataPath = path;
                            metadataPath += L".meta.txt";
                            std::ofstream metadata(metadataPath, std::ios::trunc);
                            if (metadata) {
                                metadata << "format=" << static_cast<std::uint32_t>(result.format) << '\n';
                                metadata << "width=" << result.width << '\n';
                                metadata << "height=" << result.height << '\n';
                                metadata << "bytes=" << result.data.size() << '\n';
                                metadata << "white_pixels=" << whitePixels << '\n';
                                metadata << "opaque_pixels=" << opaquePixels << '\n';
                                metadata << "all_white_16x16_tiles=" << allWhiteTiles << '\n';
                                if (!result.layouts.empty()) {
                                    metadata << "offset=" << result.layouts.front().offset << '\n';
                                    metadata << "row_pitch=" << result.layouts.front().rowPitch << '\n';
                                }
                            }
                            spdlog::info(
                                "Color output readback: bytes={} dimensions={}x{} white_pixels={} all_white_16x16_tiles={} output='{}'.",
                                result.data.size(), result.width, result.height, whitePixels, allWhiteTiles,
                                path.string());
                        });
                }
            }
            if (outputPath) {
                std::free(outputPath);
            }
        }
        static bool materialBufferReadbackRequested = false;
        if (!materialBufferReadbackRequested && m_totalFramesRendered >= 120u &&
            currentRenderGraph && m_pMaterialManager) {
            wchar_t* outputPath = nullptr;
            size_t outputPathLength = 0;
            if (_wdupenv_s(
                    &outputPath,
                    &outputPathLength,
                    L"SARP_MATERIAL_BUFFER_READBACK_PATH") == 0 &&
                outputPath != nullptr && outputPath[0] != L'\0') {
                const std::filesystem::path path(outputPath);
                std::free(outputPath);
                outputPath = nullptr;
                if (auto* readbackService = m_readbackCaptures.get()) {
                    const auto lease = m_context.publishedManifestLease;
                    const auto published = lease ? lease->state : nullptr;
                    const auto materialState = published
                        ? published->materials.payload.Get<br::render::PublishedMaterialState>() : nullptr;
                    if (materialState && materialState->baseTable && materialState->coverageTable) {
                        auto metadataPath = path;
                        metadataPath += L".meta.txt";
                        std::ofstream metadata(metadataPath, std::ios::trunc);
                        if (metadata) {
                            metadata << "epoch=" << published->epoch << '\n';
                            metadata << "lease_sequence=" << lease->sequence << '\n';
                            metadata << "lease_frame_slot=" << lease->frameSlot << '\n';
                            metadata << "revision=" << published->materials.revision << '\n';
                            metadata << "bins=" << materialState->binsUsed << '\n';
                            metadata << "active_bins=" << materialState->activeBinKeys.size() << '\n';
                            for (std::size_t index = 0;
                                index < materialState->activeBinKeys.size() &&
                                index < materialState->activeBins.size(); ++index) {
                                metadata << "active[" << index << "].key=0x" << std::hex
                                    << materialState->activeBinKeys[index] << std::dec
                                    << " slot=" << materialState->activeBins[index] << '\n';
                            }
                        }
                        const auto requestTable = [readbackService, &path, published](
                            const char* label,
                            const std::shared_ptr<const br::render::PublishedGpuBufferVersion>& table,
                            org::Resource* captureResource = nullptr) {
                            if (!table || !table->resource || !table->image) return;
                            auto tablePath = path;
                            tablePath += std::filesystem::path(fmt::format(".{}.bin", label));
                            const auto expected = table->MaterializeCpuImage();
							auto expectedPath = tablePath;
							expectedPath += L".expected";
							std::ofstream expectedOutput(expectedPath, std::ios::binary | std::ios::trunc);
							if (expectedOutput && !expected->empty()) {
								expectedOutput.write(reinterpret_cast<const char*>(expected->data()),
									static_cast<std::streamsize>(expected->size()));
							}
                            const auto resourceID = table->resource->GetGlobalResourceID();
                            const br::render::ArtifactSnapshot* tableArtifact = nullptr;
                            for (const auto& dependency : published->materials.dependencyClosure) {
                                const auto root = dependency.payload
                                    .Get<br::render::RendererStateFragmentArtifact>();
                                const auto dependencyTable = root
                                    ? root->fragment.payload
                                        .Get<br::render::PublishedGpuBufferVersion>() : nullptr;
                                if (dependencyTable == table) {
                                    tableArtifact = &dependency;
                                    break;
                                }
                            }
                            auto tableMetadataPath = tablePath;
                            tableMetadataPath += L".meta.txt";
                            std::ofstream tableMetadata(tableMetadataPath, std::ios::trunc);
                            if (tableMetadata) {
                                tableMetadata << "manifest_epoch=" << published->epoch << '\n';
                                tableMetadata << "manifest_material_revision="
                                    << published->materials.revision << '\n';
                                tableMetadata << "manifest_material_root_kind="
                                    << static_cast<std::uint32_t>(
                                        published->materials.publicationRoot.address.kind) << '\n';
                                tableMetadata << "manifest_material_root_primary="
                                    << published->materials.publicationRoot.address.primaryID << '\n';
                                tableMetadata << "manifest_material_root_variant="
                                    << published->materials.publicationRoot.address.variantID << '\n';
                                tableMetadata << "buffer_revision=" << table->revision << '\n';
                                tableMetadata << "buffer_write_sequence="
                                    << table->writeSequence << '\n';
                                tableMetadata << "buffer_content_version="
                                    << table->contentVersion << '\n';
                                tableMetadata << "buffer_backing_generation="
                                    << (table->lease ? table->lease->generation : 0u) << '\n';
                                tableMetadata << "resource_id=" << resourceID << '\n';
                                tableMetadata << "capture_resource_id="
                                    << (captureResource
                                        ? captureResource->GetGlobalResourceID() : resourceID) << '\n';
                                tableMetadata << "capture_matches_published="
                                    << (!captureResource || captureResource == table->resource.get()) << '\n';
                                if (tableArtifact) {
                                    tableMetadata << "artifact_kind="
                                        << static_cast<std::uint32_t>(tableArtifact->key.kind) << '\n';
                                    tableMetadata << "artifact_primary="
                                        << tableArtifact->key.primaryID << '\n';
                                    tableMetadata << "artifact_variant="
                                        << tableArtifact->key.variantID << '\n';
                                    tableMetadata << "artifact_revision="
                                        << tableArtifact->revision << '\n';
                                    tableMetadata << "artifact_generation="
                                        << tableArtifact->generation << '\n';
                                    tableMetadata << "artifact_readiness="
                                        << static_cast<std::uint32_t>(
                                            tableArtifact->readiness) << '\n';
                                }
                            }
                            readbackService->RequestReadbackCapture(
                                "EvaluateMaterialGroupsPass",
                                captureResource ? captureResource : table->resource.get(), org::RangeSpec{},
                                [tablePath, expected, resourceID, label](br::ReadbackCaptureResult&& result) {
                                    std::ofstream output(tablePath, std::ios::binary | std::ios::trunc);
                                    if (output && !result.data.empty()) {
                                        output.write(reinterpret_cast<const char*>(result.data.data()),
                                            static_cast<std::streamsize>(result.data.size()));
                                    }
                                    const auto comparedBytes = (std::min)(result.data.size(), expected->size());
                                    std::size_t firstMismatch = comparedBytes;
                                    for (std::size_t offset = 0; offset < comparedBytes; ++offset) {
                                        if (result.data[offset] != (*expected)[offset]) {
                                            firstMismatch = offset;
                                            break;
                                        }
                                    }
                                    const bool exactPrefix = result.data.size() >= expected->size() &&
                                        firstMismatch == comparedBytes;
                                    spdlog::info(
                                        "Published material GPU readback: table={} resource={} gpuBytes={} expectedBytes={} exactPrefix={} firstMismatch={} output='{}'.",
                                        label, resourceID, result.data.size(), expected->size(), exactPrefix,
                                        firstMismatch == comparedBytes ? UINT64_MAX : firstMismatch,
                                        tablePath.string());
                                });
                        };
                        materialBufferReadbackRequested = true;
                        requestTable("base", materialState->baseTable);
                        requestTable("coverage", materialState->coverageTable);
                        const auto textureImages = published->textureImages.payload
                            .Get<br::render::PublishedTextureImageTable>();
                        if (textureImages && textureImages->table) {
                            const auto* textureStreaming = m_pMaterialManager
                                ? m_pMaterialManager->GetTextureStreamingManager() : nullptr;
                            const auto boundTextureTable = textureStreaming
                                ? textureStreaming->ResolvePublishedImageTableResourceForDiagnostics()
                                : std::shared_ptr<org::Resource>{};
							const auto readbackAnchor = textureStreaming
								? textureStreaming->PublishedImageTableReadbackAnchorForDiagnostics()
								: std::shared_ptr<org::Resource>{};
                            // Request the resolver-selected published backing directly.  The
                            // logical bootstrap resource is only the resolver fallback; passing
                            // it to the readback service captures that stale backing rather than
                            // the resource whose descriptor is selected for this pass.
                            requestTable("texture-images", textureImages->table,
								boundTextureTable ? boundTextureTable.get() :
									(readbackAnchor ? readbackAnchor.get() : nullptr));
                        }

                        const auto requestTexture = [readbackService, &path](
                            const char* label, const std::shared_ptr<org::Resource>& texture) {
                            if (!texture) return;
                            auto texturePath = path;
                            texturePath += std::filesystem::path(fmt::format(".{}.bin", label));
                            const auto resourceID = texture->GetGlobalResourceID();
                            readbackService->RequestReadbackCapture(
                                "EvaluateMaterialGroupsPass", texture.get(), org::RangeSpec{},
                                [texturePath, resourceID, label](br::ReadbackCaptureResult&& result) {
                                    std::ofstream output(texturePath, std::ios::binary | std::ios::trunc);
                                    if (output && !result.data.empty()) {
                                        output.write(reinterpret_cast<const char*>(result.data.data()),
                                            static_cast<std::streamsize>(result.data.size()));
                                    }
                                    auto textureMetadataPath = texturePath;
                                    textureMetadataPath += L".meta.txt";
                                    std::ofstream textureMetadata(textureMetadataPath, std::ios::trunc);
                                    if (textureMetadata) {
                                        textureMetadata << "resource_id=" << resourceID << '\n';
                                        textureMetadata << "format="
                                            << static_cast<std::uint32_t>(result.format) << '\n';
                                        textureMetadata << "width=" << result.width << '\n';
                                        textureMetadata << "height=" << result.height << '\n';
                                        textureMetadata << "depth=" << result.depth << '\n';
                                        textureMetadata << "bytes=" << result.data.size() << '\n';
                                        textureMetadata << "layouts=" << result.layouts.size() << '\n';
                                        for (std::size_t index = 0; index < result.layouts.size(); ++index) {
                                            const auto& layout = result.layouts[index];
                                            textureMetadata << "layout[" << index << "].offset="
                                                << layout.offset << '\n';
                                            textureMetadata << "layout[" << index << "].row_pitch="
                                                << layout.rowPitch << '\n';
                                        }
                                    }
                                    spdlog::info(
                                        "Published material pixel readback: texture={} resource={} bytes={} dimensions={}x{} output='{}'.",
                                        label, resourceID, result.data.size(), result.width, result.height,
                                        texturePath.string());
                                });
                            auto requestMetadataPath = texturePath;
                            requestMetadataPath += L".request.txt";
                            std::ofstream requestMetadata(requestMetadataPath, std::ios::trunc);
                            if (requestMetadata) {
                                requestMetadata << "resource_id=" << resourceID << '\n';
                                requestMetadata << "requested=1\n";
                            }
                        };
                        requestTexture("hdr", m_attachedResolutionObjects ? m_attachedResolutionObjects->hdrColor : nullptr);
                        if (const auto* primaryView = m_pViewManager
                                ? m_pViewManager->Get(m_context.primaryViewID) : nullptr) {
                            requestTexture("visibility", primaryView->gpu.visibilityBuffer);
                        }
                        requestTexture("surface-base-color", currentRenderGraph->RequestCurrentResource(
                            Builtin::Surface::BaseColorOpacity, true));
                        requestTexture("surface-records", currentRenderGraph->RequestCurrentResource(
                            Builtin::Surface::Records, true));
                    }
                }
            }
            std::free(outputPath);
        }

    };

    auto& deviceManager = DeviceManager::GetInstance();

    // Texture jobs (mips, BC7) execute in their own graph, ahead of the frame graph.
    if (m_textureJobs) {
        runCapturedStage("TextureJobs", [&]() {
            m_textureJobs->Execute();
        });
    }
    // Environment conversion, prefiltering and SH likewise.
    if (m_environmentJobs) runCapturedStage("EnvironmentJobs", [&]() {
        m_pEnvironmentManager->ReleaseUploadedWork();
        m_environmentJobs->Execute();
    });
    runCapturedStage("RenderGraphUpdate", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::RenderGraphUpdate");
        if (m_dynamicPresentationColor &&
            m_preparationFrameIndex < m_presentationColorResources.size()) {
            m_dynamicPresentationColor->SetResource(
                m_presentationColorResources[m_preparationFrameIndex]);
        }
        // CLod's moved shadow casters this frame, against the instance transforms the frame's published object buffers hold
        // (BrCLodInstanceChanges), and the casters whose material changes their shape, against the material storage it binds.
        if (m_clodInstanceChanges) {
            br::render::BrCLodInstanceChanges::MaterialFrame materials;
            materials.timeMoved = ResourceManager::GetInstance().MaterialTimeMoved();
            std::optional<std::uint64_t> publishedTransforms;
            const std::optional<std::uint64_t> publishedDrawSet = PublishedDrawSetSequence();
            std::optional<br::render::BrCLodInstanceChanges::PublishedLists> publishedLists;
            if (const auto& published = m_context.publishedRendererState) {
                if (const auto indirect = published->indirectWorkloads.payload.Get<br::render::PublishedIndirectState>())
                    publishedLists = { published->indirectWorkloads.revision, indirect->activeListsComplete };
                if (const auto objects = published->drawRecords.payload.Get<br::render::PublishedObjectBufferState>()) {
                    if (const auto version = objects->FindVersion(br::render::kObjectInstanceTransformVariant))
                        publishedTransforms = version->writeSequence;
                }
                if (const auto modules = published->modules.payload.Get<br::render::PublishedModuleState>())
                    materials.publishedRoot = modules->revision;
            }
            m_clodInstanceChanges->BeginFrame(publishedTransforms, materials, publishedDrawSet, publishedLists);
        }
        ExecuteFrameGraph(context);
    });
    ProbeGraphicsCommandListCreation(deviceManager.GetDevice(), "after RenderGraphUpdate");

    // Clear transform-update tags only after render-graph update so passes such as
    // virtual shadow invalidation can still consume same-frame movement signals.
    // Renderables remain dirty for one additional frame. That second upload copies
    // the current model into prevModel, preventing a one-frame transform change
    // from producing motion vectors indefinitely while the object is static.
    world.defer_begin();
    m_renderTransformUpdatedCleanupQuery.each([](flecs::entity e) {
        if (!e.has<Components::RenderableObject>()) {
            e.remove<Components::RenderTransformUpdated>();
        } else if (e.has<Components::RenderTransformNeedsConvergence>()) {
            e.remove<Components::RenderTransformNeedsConvergence>();
            e.remove<Components::RenderTransformUpdated>();
        } else {
            e.add<Components::RenderTransformNeedsConvergence>();
        }
    });
    world.defer_end();

    if (!m_externalSceneMode) {
        runCapturedStage("ScheduleSceneUpdate", [&]() {
            BT_ZONE_SCOPE("Renderer::Update::ScheduleSceneUpdate");
            ScheduleSceneUpdateTask(elapsedSeconds);
        });
    }

    runCapturedStage("BeginUploadPolicyFrame", [&]() {
        BT_ZONE_SCOPE("Renderer::Update::BeginUploadPolicyFrame");
        org::runtime::BeginUploadPolicyFrame();
    });

    runCapturedStage("FrameMaintenance", [&]() {
        if (currentRenderGraph) {
            BT_ZONE_SCOPE("Renderer::Update::FrameStatistics");
            if (auto* statisticsService = m_orgRuntime->Statistics().get()) {
                // A long wait means the GPU fell a whole backlog behind. Only then, name the slowest passes of the last run
                // retired, per queue, and how much of the queue's span they leave idle.
                constexpr double kHitchWaitMs = 50.0;
                const bool hitch = m_lastWaitForFrameMs > kHitchWaitMs;
                if (hitch) {
                    std::string hitchReport;
                    // A copy: builds register passes on the build thread (IStatisticsService::PassIndices).
                    const auto passIndices = statisticsService->PassIndices();
                    const auto& names = passIndices->names;
                    const auto describeQueue = [&](const char* queueName, std::vector<CompletedPassStamp> stamps) {
                        if (stamps.empty()) return;
                        uint64_t first = UINT64_MAX;
                        uint64_t last = 0u;
                        double busyMs = 0.0;
                        double ticksToMs = 0.0;
                        for (const auto& stamp : stamps) {
                            first = (std::min)(first, stamp.begin);
                            last = (std::max)(last, stamp.end);
                            busyMs += stamp.milliseconds;
                            if (ticksToMs == 0.0) ticksToMs = stamp.milliseconds / static_cast<double>(stamp.end - stamp.begin);
                        }
                        std::sort(stamps.begin(), stamps.end(), [](const auto& a, const auto& b) { return a.milliseconds > b.milliseconds; });
                        hitchReport += fmt::format(" | {} span {:.1f} ms, passes {:.1f} ms:", queueName, static_cast<double>(last - first) * ticksToMs, busyMs);
                        for (size_t i = 0; i < stamps.size() && i < 6u; ++i)
                            if (stamps[i].passIndex >= 0 && static_cast<size_t>(stamps[i].passIndex) < names.size())
                                hitchReport += fmt::format(" {}={:.2f}", names[stamps[i].passIndex], stamps[i].milliseconds);
                    };
                    describeQueue("compute", m_completedPassStamps[1]);
                    describeQueue("graphics", m_completedPassStamps[0]);
                    spdlog::warn("Renderer hitch passes: frame {}{}", m_totalFramesRendered, hitchReport);
                }
            }
        }
        });
    ProbeGraphicsCommandListCreation(deviceManager.GetDevice(), "after FrameMaintenance");
}

void Renderer::OnFrameHostRunCompleted(uint64_t hostFrame, const org::runtime::IStatisticsService& stats) {
    const auto& completed = stats.GetCompletedTimestamps();
    // BASICRENDERER_GPU_TIMELINE_PATH: every pass timestamp of the runs retired in frames [first, first + count) as CSV
    // (BASICRENDERER_GPU_TIMELINE_FRAMES=first:count, default 1500:300), for looking at idle time per queue; a side file
    // (.epochs.csv) has each pass's frame epoch.
    static const auto timeline = []() {
        struct Timeline { std::string path; uint64_t first = 1500, count = 300; };
        Timeline t;
        if (const char* path = std::getenv("BASICRENDERER_GPU_TIMELINE_PATH")) t.path = path;
        if (const char* frames = std::getenv("BASICRENDERER_GPU_TIMELINE_FRAMES"))
            std::sscanf(frames, "%llu:%llu", reinterpret_cast<unsigned long long*>(&t.first), reinterpret_cast<unsigned long long*>(&t.count));
        return t;
    }();
    static std::ofstream timelineOut;
    constexpr char kEndOfLine = 10;
    static bool timelineDone = false;
    if (!timeline.path.empty() && !timelineDone && m_totalFramesRendered >= timeline.first) {
        if (m_totalFramesRendered >= timeline.first + timeline.count) {
            timelineOut.close();
            timelineDone = true;
        } else {
            if (!timelineOut.is_open()) {
                timelineOut.open(timeline.path, std::ios::trunc);
                timelineOut << "frame,host_frame,queue,kind,name,begin,end,ms" << kEndOfLine;
                std::ofstream epochs(timeline.path + ".epochs.csv", std::ios::trunc);
                if (m_knownPassEpochs)
                    for (const auto& [pass, epoch] : *m_knownPassEpochs) epochs << pass << ',' << epoch << kEndOfLine;
            }
            for (const auto& stamp : completed)
                timelineOut << m_totalFramesRendered << ',' << hostFrame << ',' << (stamp.queueKind == rhi::QueueKind::Compute ? 1 : 0) << ','
                    << static_cast<int>(stamp.kind) << ',' << stamp.name << ',' << stamp.beginTick << ',' << stamp.endTick << ','
                    << stamp.milliseconds << kEndOfLine;
        }
    }
    // The hitch log's copy: the queue's passes of the last run that had any.
    bool cleared[2] = { false, false };
    for (const auto& stamp : completed) {
        if (stamp.kind != org::runtime::TimestampRangeKind::Pass || stamp.endTick <= stamp.beginTick) continue;
        const size_t queue = stamp.queueKind == rhi::QueueKind::Compute ? 1 : 0;
        if (!cleared[queue]) {
            m_completedPassStamps[queue].clear();
            cleared[queue] = true;
        }
        m_completedPassStamps[queue].push_back({ stamp.passIndex, stamp.beginTick, stamp.endTick, stamp.milliseconds });
    }
}

uint64_t Renderer::ComputeEnvironmentRevision() const {
    // Order-sensitive mix of the active environment and its work queues' progress.
    uint64_t hash = 14695981039346656037ull;
    auto mix = [&hash](uint64_t value) { hash = (hash ^ value) * 1099511628211ull; };
    mix(m_currentEnvironment ? uint64_t(m_currentEnvironment->GetEnvironmentIndex()) + 1u : 0u);
    mix(reinterpret_cast<uintptr_t>(m_currentEnvironment.get()));
    const auto conversion = m_environmentWorkServices.conversion.ReadCounters();
    const auto sh = m_environmentWorkServices.sphericalHarmonics.ReadCounters();
    for (const uint64_t value : { conversion.accepted, conversion.submitted, conversion.discarded, sh.accepted, sh.submitted, sh.discarded }) {
        mix(value);
    }
    return hash;
}
