//
// Created by matth on 6/25/2024.
//

#include "Assets/Textures/Pipeline/TexturePipelineArtifacts.h"
#include "Runtime/GraphIntegration/TextureJobGraph.h"
#include "OpenRenderGraph/GraphHost.h"
#include "Render/FeatureDomainRegistry.h"
#include "Runtime/Renderer/FrameBuildWorker.h"
#include "Runtime/GraphIntegration/FrameBuild.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodBuildContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "Runtime/GraphIntegration/EnvironmentJobGraph.h"
#include "../../../generated/BuiltinResources.h"
#include <BasicRenderer/Renderer.h>
#include <ORGMaterials/MaterialsModule.h>
#include <ORGModuleServices/FrameTransients.h>
#include "Modules/BrModuleTextureService.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "OpenRenderGraph/Runtime.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include <spdlog/spdlog.h>
#include <rhi_debug.h>
#include <rhi_interop.h>
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include "Runtime/Resources/ResourceManager.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include "Runtime/IO/DirectStorageManager.h"
#include "Scene/Objects/IndirectCommandBufferManager.h"
#include "Runtime/Device/DescriptorHeapManager.h"
#include "Pipeline/PipelineState/CommandSignatureManager.h"
#include "Runtime/IO/ReadbackManager.h"
#include "Runtime/IO/ReadbackCaptureService.h"
#include "Pipeline/PipelineState/OrgPipelineCompiler.h"
#include "Pipeline/PipelineState/PipelineLibrary.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Animation/Skeletons/SkeletonManager.h"
#include "Assets/Textures/TextureFactory.h"
#include "Lighting/Environment/EnvironmentManager.h"
#include "Lighting/Lights/LightManager.h"
#include "Integrations/Materials/Store/MaterialManager.h"
#include "Integrations/Terrain/BrTerrain.h"
#include <ORGMaterials/Slab/SlabReference.h>
#include <BasicRenderer/Assets/CachePaths.h>
#include "Assets/Textures/Streaming/TextureStreamingManager.h"
#include "Integrations/CLod/MeshManager.h"
#include "Diagnostics/Menu/Menu.h"
#include "PostProcessing/FidelityFX/FFXManager.h"
#include "PostProcessing/Upscaling/UpscalingManager.h"
#include "Scene/Objects/ObjectManager.h"
#include "Scene/ECS/ECSManager.h"
#include "Scene/ECS/RendererECSManager.h"
#include "Scene/Views/ViewManager.h"
#include "Terrain/Residency/TerrainManager.h"
#include <ORGClusterLOD/Runtime/CLodHost.h>
#include <ORGClusterLOD/Runtime/CLodRayTracing.h>
#include "Runtime/Device/DeletionManager.h"
#include "Render/Runtime/OpenRenderGraphSettings.h"
#include "Render/Runtime/UploadPolicyServiceAccess.h"
#include "Runtime/Publication/PersistentRendererPublication.h"
#include "Runtime/GraphIntegration/StateProducerRegistrations.h"
#include "Assets/Textures/Streaming/TextureBindingArtifacts.h"
#include "Terrain/Residency/TerrainStateArtifacts.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodModule.h"
#include "Integrations/CLod/GeometryBufferStateArtifacts.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/CLod/Publication/CLodResidencyStorageArtifacts.h"
#include "Integrations/CLod/Publication/GeometryResidencyStateArtifacts.h"
#include "Runtime/Publication/StaticStateArtifacts.h"
#include <BasicRenderer/Streaming/StaticSceneArtifacts.h>
#include <BasicRenderer/Diagnostics/NvPerfIntegration.h>
#include "Resources/Resource.h"
#include "Runtime/Scheduling/TbbTaskService.h"
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include "Runtime/Publication/BrModulePublicationService.h"
#include "Runtime/Publication/StateBuildRetry.h"
#include "Scene/Ingestion/SceneRetirementQueue.h"
#include "Camera/Lens/LensManager.h"
#include "Camera/Lens/GhostFlareManager.h"

void Renderer::SignalFence(rhi::Queue commandQueue, uint8_t frameIndexToSignal) {
    // Signal the fence
    const UINT64 nextFrameFenceValue = m_currentFrameFenceValue + 1;
	const rhi::Result signalResult = commandQueue.Signal({ m_frameFence->GetHandle(), nextFrameFenceValue });
    if (signalResult != rhi::Result::Ok) {
        spdlog::error(
            "Renderer::SignalFence failed frameIndex={} target={} current={} completed={} result={}",
            frameIndexToSignal,
            nextFrameFenceValue,
            m_currentFrameFenceValue,
            m_frameFence ? m_frameFence->GetCompletedValue() : 0u,
            rhi::ResultName(signalResult));
        return;
    }
    m_currentFrameFenceValue = nextFrameFenceValue;

    // Store the fence value for the current frame
    m_frameFenceValues[frameIndexToSignal] = m_currentFrameFenceValue;
    spdlog::debug(
        "Renderer::SignalFence queued frameIndex={} target={} completed={}",
        frameIndexToSignal,
        m_currentFrameFenceValue,
        m_frameFence ? m_frameFence->GetCompletedValue() : 0u);
}

void Renderer::AdvanceFrameIndex() {
    // The swapchain image is read where the present is made, on the submission thread (EnqueuePresent): the slot goes round robin.
    m_frameIndex = (m_frameIndex + 1) % m_numFramesInFlight;
    m_totalFramesRendered += 1;
}

void Renderer::StallPipeline(std::string_view reason) {
    ++m_resolutionStats.stallPipelineCalls;
    m_resolutionStats.lastStallReason = std::string(reason);
    // A frame build in flight was made from what the caller is about to replace (shader reload's pipelines): it is dropped, and the
    // next build runs on the render thread, so the attached graph renders no frame against the replaced resources.
    DiscardFrameBuildInFlight("a GPU idle wait");
    m_nextFrameBuildSynchronous = true;
    // What the submission thread holds goes to the queues first, presents included: the waits below then cover it.
    if (m_frameHost) {
        ++m_submissionDrains;
        m_frameHost->DrainSubmissions("StallPipeline");
    }
    for (uint8_t i = 0; i < m_numFramesInFlight; ++i) {
        WaitForFrame(i);
    }
    auto& devices = DeviceManager::GetInstance();
    spdlog::info("Renderer::StallPipeline ({}) waiting for all initialized devices idle", reason);
    if (rhi::Failed(devices.GetDevice().WaitIdle()))
        throw std::runtime_error("Primary device idle wait failed; GPU ownership must be retained");
    if (devices.IsMultiRHIEnabled()) {
        if (rhi::Failed(devices.GetPeerDevice().WaitIdle()))
            throw std::runtime_error("Peer device idle wait failed; GPU ownership must be retained");
    }
    spdlog::info("Renderer::StallPipeline all initialized devices idle complete");
}

void Renderer::Cleanup() {
    spdlog::info("In cleanup");
    auto retiringDescriptors = m_frameHost ? m_orgRuntime->Descriptors() : nullptr;
	auto retiringIngestionGeneration = m_sceneIngestionServices.execution.generation;
    // A frame build in flight goes first: it builds against the host and the services torn down below.
    DiscardFrameBuildInFlight("shutdown");
    m_frameBuildWorker.reset();
    // The frame's executions and present still queued on the submission thread run before the graphs stop.
    if (m_frameHost) m_frameHost->DrainSubmissions("shutdown");
    for (const auto host : FrameGraphHostEpochs())
        if (auto* graph = FrameGraph(host)) graph->StopFrameProduction();
    // Wait for all GPU frames to complete
	spdlog::info("Stalling pipeline for cleanup");
	StallPipeline("shutdown");
    // The streaming service outlives the graphs' extension instances; it stops here, before the graphs and their buffers go.
    if (m_producerPersistentState && m_producerPersistentState->clodStreaming) org::clod::DetachCLodStreamingGraph(*m_producerPersistentState->clodStreaming);
    // It holds the path tracer's accumulation buffer and dispatch arguments, which must go before the allocator does.
    m_pathTraceState.reset();
    // The cross-epoch objects go with the graphs that use them.
    m_frameInterface.reset();
    // Its worker posts to the state graph and its published buffer is a graph version: both go before the graph does.
    if (m_ghostFlareManager) m_ghostFlareManager->Shutdown();
    m_ghostFlareManager.reset();
    if (m_lensManager) m_lensManager->Shutdown();
    m_lensManager.reset();
	// The update task writes the scene world and the bridge. Its last snapshot is not drawn any more.
	WaitForSceneUpdateTask();
	{
		std::scoped_lock lock(m_sceneSnapshotMutex);
		m_completedSceneSnapshot.reset();
	}
	if (currentScene) {
		currentScene->Deactivate();
	}
	ClearExternalSnapshotMeshRegistrations();
	m_sceneRenderBridge.Clear(GetSceneIngestionServices());
	// The device is idle: what departed objects still hold goes back while its managers work. Mesh instances that go later find
	// the queue gone and give nothing back.
	if (m_sceneRetirements) {
		for (const auto& release : m_sceneRetirements->TakeAll()) release();
		m_sceneRetirements.reset();
	}
	m_sceneIngestionServices = {};
	m_renderSyncObjectQuery = {};
	m_renderSyncCameraQuery = {};
	m_renderSyncLightQuery = {};
	m_renderTransformUpdatedCleanupQuery = {};
	m_renderSyncQueriesBuilt = false;
	if (m_pMaterialManager) {
		// Its acceptance tasks use the texture streaming, the request service and the module publications, which all go below.
		m_pMaterialManager->StopAcceptance();
		m_pMaterialManager->ShutdownTextureStreaming();
		// No binding is accepted any more, so the store knows every generated file this run wanted.
		br::render::PruneGeneratedMaterialProgramSources();
	}
	// Its last user (the texture transfer service's failure path) has stopped.
	DeviceManager::GetInstance().SetSubmissionDrain({});
	spdlog::info("Cleaning up resources");
    // Desired-state jobs borrow the request service. Its Stop flag cannot be
    // read safely after destruction: join the producer before closing/freeing
    // that service (ASAN caught SubmitLatest racing the old reset order).
    if (m_pIndirectCommandBufferManager) {
        m_pIndirectCommandBufferManager->Shutdown();
    }
    // Its publish task borrows the request service too. After the indirect builds, which read the object manager's gate state.
    if (m_pObjectManager) m_pObjectManager->StopDesiredBufferStatePublish();
    // Close the renderer-state request boundary before any upload/descriptor
    // service it can target is destroyed. CancelAndWait also prevents a late
    // producer completion from publishing into manager teardown.
    m_sceneIngestionServices.execution.stateRequests = nullptr;
	if (m_pMeshManager) m_pMeshManager->SetRendererStateRequestService(nullptr);
    if (m_rendererStateCommitScope.Valid()) {
        m_rendererStateCommitScope.CancelAndWait();
        m_rendererStateCommitScope = {};
    }
    if (m_presentationTailScope.Valid()) {
        m_presentationTailScope.CancelAndWait();
        m_presentationTailScope = {};
    }
    // Its families post through the request service, and hold backings: both go before it does.
    if (m_modulePublications) {
        br::render::SetModulePublicationService({});
        m_modulePublications->Shutdown();
        m_modulePublications.reset();
    }
    // The graph's ready callback and its clients' continuations call the service, so the service is freed only once the graph
    // has joined its tasks. It refers to the graph and goes first of the two.
    if (m_rendererStateRequests) m_rendererStateRequests->Stop();
    if (m_asyncStateGraph) m_asyncStateGraph->Shutdown();
    m_rendererStateRequests.reset();
    m_asyncStateGraph.reset();
	// Static-scene clients share this generation cell with the renderer. Clear it
	// only after every request producer has joined, so late admission observes a
	// closed service boundary and old backend generations can be destroyed.
	if (retiringIngestionGeneration) {
		retiringIngestionGeneration->uploads.store({}, std::memory_order_release);
		retiringIngestionGeneration->descriptors.store({}, std::memory_order_release);
	}
    if (m_rendererStatePublisher) {
        m_context.publishedRendererState.reset();
        m_context.publishedManifestLease.reset();
        br::render::PublishedStateSource::SetProcessSource({});
        m_rendererStatePublisher->Shutdown();
        m_rendererStatePublisher.reset();
    }
    // Version families retain their latest immutable GPU backing to seed a
    // successor request.  Producer shutdown above guarantees there can be no
    // more requests, so release those device-bound roots before descriptor and
    // allocator teardown rather than waiting for Renderer destruction.
    for (auto& family : m_lightTableFamilies) family.reset();
    for (auto& family : m_poseTableFamilies) family.reset();
    // The environment job graph goes before the upload services, while every queue it may have waited on still exists.
    m_environmentJobs.reset();
    if (m_frameHost) {
        // Publication and texture-streaming producers have now stopped. Cover
        // submissions made after the first wait before cleaning their services.
        StallPipeline("shutdown, after the producers stopped");
        if (auto* uploadService = m_orgRuntime->Uploads().get()) {
            uploadService->Cleanup();
        }
        if (m_uploadPolicyService) {
            m_uploadPolicyService->Cleanup();
        }
        if (m_readbackCaptures) {
            m_readbackCaptures->Shutdown();
        }
    }
    for (const auto host : FrameGraphHostEpochs())
        if (auto* graph = FrameGraph(host)) graph->ShutdownTaskWorkers();
    // Readback reservations are graph users. Join or cancel those users before
    // closing admission and detaching the shared request state.
    if (m_pReadbackManager) {
        m_pReadbackManager->Cleanup();
    }
    org::SetAsyncBufferBackingResizeScheduler({});
    TaskSchedulerManager::GetInstance().Cleanup();
    ::ResourceManager::GetInstance().Cleanup();
    m_coreResourceProvider.Cleanup();
    // The host retires its graphs and waits only for their own work (the device is idle by now).
    if (m_frameHost) m_frameHost->DestroyGraph();
    m_frameHost.reset();
    m_frameHostExtensionIds.clear();
    m_frameIoService.reset();
    currentRenderGraph = nullptr;
    // These hold flecs queries, which must go before the world does.
    m_frameBuild.reset();
    m_epochBuilds.clear();
    if (m_pObjectManager) m_pObjectManager->SetStaticShadowChangeCallback({}); // it holds m_clodInstanceChanges
    m_clodInstanceChanges.reset();
    m_debugSceneSnapshots.reset();
    m_publishedResourceEntities.clear();
    // CLod's diagnostics directory lists this renderer's resources; it empties with the ECS world they were published in before.
    org::clod::ResetCLodDiagnostics();
    // Cleanup tears down the device. Preserve the state container so a module
    // owner can replay CPU scene metadata, but discard all device-bound state.
    m_producerPersistentState->terrain.reset();
    m_producerPersistentState->directionalVsm.InvalidateGpuState();
    m_producerPersistentState->virtualShadowInvalidations.reset();
    m_producerPersistentState->clodStreaming.reset();
    org::runtime::SetActiveUploadPolicyService(nullptr);
    m_uploadPolicyService.reset();
    m_renderGraphRuntimeInitialized = false;
    m_currentEnvironment.reset();
    m_defaultEnvironmentCubemap.reset();
    m_defaultEnvironmentPrefilteredCubemap.reset();
	currentScene.reset();
	m_sceneEntityMaterializationService.Configure(nullptr, nullptr, nullptr, nullptr);
	m_poseInstanceRegistrationService.Configure(nullptr, {});
	m_sceneRenderableResidencyService.Configure(nullptr, nullptr, {});
	m_pIndirectCommandBufferManager.reset();
	m_depthHistory.Clear();
	m_pViewManager.reset();
	m_pLightManager.reset();
	// The object manager reads the mesh manager's geometry sequence on commit.
	if (m_pObjectManager) m_pObjectManager->SetGeometryCoverageSource({});
	// The material manager's commits write the mesh manager's template rows.
	if (m_pMaterialManager) m_pMaterialManager->SetDisplacementBoundsObserver({});
	// Its cache job reads the mesh manager.
	if (m_clodRayTracingSystem) m_clodRayTracingSystem->Shutdown();
	m_pMeshManager.reset();
	m_pObjectManager.reset();
    m_pMaterialManager.reset();
    m_pEnvironmentManager.reset();
	m_pTerrainManager.reset();
	m_pSkeletonManager.reset();
    m_pReadbackManager.reset();
    m_readbackCaptures.reset();
    m_textureJobs.reset();  // its passes are the factory's
    m_materialsModule.reset();  // its lookup tables are the factory's
    br::SetModuleTextureFactory(nullptr);
    m_pTextureFactory.reset();
    m_clodRayTracingSystem.reset();
    m_context = {};
    m_frameInputs.reset();
    m_lastFrameUpdate.reset();
    m_lastFrameRender.reset();
    m_materialEvaluationInputs = {};
    m_blueNoiseTexture.reset();
    m_lpmConstants.reset();
    m_adaptedLuminance.reset();
    m_brdfLut.reset();
    m_dynamicBackbuffer.reset();
    m_dynamicPresentationColor.reset();
    m_presentationColorResources.clear();
    m_buildResolutionObjects.reset();
    m_attachedResolutionObjects.reset();
    m_lightGridAttached.reset();
    m_lastLightSourceRevision = 0;
    m_lastPoseSourceRevision = 0;
    m_poseStateRevision = 0;
    m_lightTablesUploaded = false;
    m_backbufferResources.clear();
    renderTargets.clear();
    m_commandLists.clear();
    m_commandAllocators.clear();
    m_frameFence.Reset();
    m_readbackFence.Reset();
    m_copyReadbackFence.Reset();
    m_legacyReadbackFence.Reset();
    m_frameFenceValues.clear();
    rtvHeap.Reset();
    m_settingsSubscriptions.clear();
    m_warnedUsingFallbackEnvironment = false;
    m_warnedNullScene = false;
    m_warnedMissingPrimaryCamera = false;
	spdlog::info("Cleaning up singletons");
    Material::DestroyDefaultMaterial();
    Menu::GetInstance().Cleanup();
    CommandSignatureManager::GetInstance().Cleanup();
    org::clod::ReleaseCLodPipelines(); // CLod keeps some of PSOManager's
    PSOManager::GetInstance().Cleanup();
	FFXManager::GetInstance().Shutdown();
	UpscalingManager::GetInstance().Shutdown();
    // The scene world (Scene.cpp creates it on first use) holds the scene's entities, and through their mesh instances the
    // meshes, materials and textures they draw with. Left to static destruction it outlived the device, and a textured model
    // that was still in the scene at exit reported a live texture at allocator cleanup. Released here, those resources retire
    // through the services that are still alive below; the next Scene makes a new world.
    ECSManager::GetInstance().Cleanup();
    RendererECSManager::GetInstance().FlushDeferredWorldOperations();
    org::TrackedEntityToken::ResetHooks();
    org::Resource::ResetEntityHooks();
    // The ingestion source store borrows the renderer ECS world. Release that
    // association before the singleton destroys the world so late availability
    // checks cannot observe a dangling source boundary.
    m_sceneSourceStateStore.Reset();
    RendererECSManager::GetInstance().Cleanup();
	// ECS components and manager destructors can retire resources. Keep the
	// runtime descriptor/backing services alive through their final release.
    if (retiringDescriptors) retiringDescriptors->Cleanup();
    retiringDescriptors.reset();
	m_orgRuntime.reset();
	spdlog::info("Cleaning up swap chain");
    m_swapChain.Reset();
	spdlog::info("Cleaning up device manager");
    DirectStorageManager::GetInstance().Cleanup();
    DeviceManager::GetInstance().Cleanup();
	spdlog::info("Cleanup complete");
}

void Renderer::PrewarmStreamline() {
    if (!br::runtime::renderer_settings::IsStreamlineDisabledByEnvironment()) {
        rhi::PrewarmD3D12Streamline();
    }
}

void Renderer::Initialize(
    HWND hwnd,
    UINT x_res,
    UINT y_res,
    br::pipeline::PipelineRecipe recipe) {
    // CLod's host services: the application's module host if it set one (SetCLodModuleHost), BasicRenderer's own otherwise.
    br::render::EnsureBrCLodHostServices();
    // Texture streaming fits its windows to the same share of the budget. Under it, a loading peak's blocks go once they stay empty.
    m_memoryTarget.SetPercent(org::services::memory::BudgetTarget::kHighestPercent);
    m_blockTrim.SetReleaseIdleAfter(std::chrono::seconds(10));
    // The material compiler's reference tables (its fit checks) are cached under the cache root, beside the shaders, not in
    // %TEMP% (SlabReference.h). Read per build, so a root the host sets later still applies.
    org::materials::slab::SetReferenceTableCacheProvider([] { return GetCacheRootPath() / L"slab_reference_tables"; });
    const auto validation = recipe.Validate();
    if (!validation.valid) {
        std::string message = "Invalid renderer pipeline recipe:";
        for (const auto& error : validation.errors) {
            message += "\n - " + error;
        }
        throw std::invalid_argument(message);
    }
    m_pipelineRecipe = std::move(recipe);
    m_gtaoEnabled = m_pipelineRecipe.Contains<br::pipeline::GtaoTechnique>();
    m_clusteredLighting = m_pipelineRecipe.Contains<br::pipeline::ClusteredLightingTechnique>();
    m_bloom = m_pipelineRecipe.Contains<br::pipeline::BloomTechnique>();
#if defined(_DEBUG)
    if (!m_pipelineReplacementDebugBreakHandler) {
        m_pipelineReplacementDebugBreakHandler = [] { __debugbreak(); };
    }
#endif
    org::BufferBase::ScopedBackingMutation initializationBackingMutation;
    m_hwnd = hwnd;

    auto& settingsManager = SettingsManager::GetInstance();
    const bool enableStreamline = !br::runtime::renderer_settings::IsStreamlineDisabledByEnvironment();
    const bool enableDirectStorage = !br::runtime::renderer_settings::IsDirectStorageDisabledByEnvironment();
    settingsManager.registerSetting<uint8_t>("numFramesInFlight", m_numFramesInFlight);
    getNumFramesInFlight = settingsManager.getSettingGetter<uint8_t>("numFramesInFlight");
    settingsManager.registerSetting<rhi::Backend>("rhiBackend", rhi::Backend::D3D12);
    settingsManager.registerSetting<DirectX::XMUINT2>("renderResolution", { x_res, y_res });
    settingsManager.registerSetting<DirectX::XMUINT2>("outputResolution", { x_res, y_res });
    settingsManager.registerSetting<WindowResolutionPreset>(
        WindowResolutionPresetSettingName,
        FindClosestWindowResolutionPreset(x_res, y_res));
    settingsManager.registerSetting<UpscalingMode>(
        "upscalingMode",
        enableStreamline ? UpscalingMode::DLSS : UpscalingMode::None);
    settingsManager.registerSetting<UpscaleQualityMode>("upscalingQualityMode", UpscaleQualityMode::DLAA);
    settingsManager.registerSetting<bool>("enableDilatedMotionVectors", true);
    settingsManager.registerSetting<bool>("enableStreamline", enableStreamline);
    settingsManager.registerSetting<bool>("enableDirectStorage", enableDirectStorage);
    settingsManager.registerSetting<bool>("enableReShape", br::runtime::renderer_settings::DefaultEnableReShapeForBuild());
    settingsManager.registerSetting<bool>("reshapeSynchronousRecording", false);
    settingsManager.registerSetting<bool>("reshapeTexelAddressing", true);
    settingsManager.registerSetting<uint64_t>("reshapeGlobalFeatureMask", 0ull);
    settingsManager.registerSetting<bool>(
        "renderGraphBatchTraceEnabled",
        br::runtime::renderer_settings::ReadTruthyEnvironmentFlag("BASICRENDERER_RENDER_GRAPH_BATCH_TRACE"));
    LoadPipeline(hwnd, x_res, y_res);
    // The device exists now, and no setting or graph has read the recipe yet.
    for (const auto& reason : br::pipeline::DropUnsupportedTechniques(m_pipelineRecipe, DeviceManager::GetInstance().GetBackend()))
        spdlog::info("Renderer: {}; rendering without it.", reason);
    DirectStorageManager::GetInstance().Initialize();
    ProbeGraphicsCommandListCreation(DeviceManager::GetInstance().GetDevice(), "after LoadPipeline");
    UpscalingManager::GetInstance().InitSL();
    SetSettings();
    SyncOpenRenderGraphSettings(m_numFramesInFlight);
    RendererECSManager::GetInstance().Initialize();
    // Before the renderer's tracking hooks: the runtime installs ORG's, which these replace.
    {
        auto tasks = std::make_shared<br::TbbTaskService>();
        m_orgRuntime = org::Runtime::Create({.device = DeviceManager::GetInstance().GetDevice(),
            .backend = DeviceManager::GetInstance().GetBackend(), .slots = m_numFramesInFlight,
            .tasks = tasks});
        // BasicRenderer's optional-resource domains: a pipeline's optional slots under these prefixes bind as absent while the
        // domain's feature is inactive. ORG no longer knows BasicRenderer's names, so the host registers them.
        org::FeatureDomainRegistry::Get().RegisterResourceDomain(org::ResourceIdentifier{ "Builtin::Shadows" },
            org::FeatureDomainIdentifier{ "Builtin::FeatureDomains::Shadows" });
        // The virtual shadow map's resources go by their logical names (Vsm::*) in the VSM's, CLod's and the receivers' passes.
        org::FeatureDomainRegistry::Get().RegisterResourceDomain(org::ResourceIdentifier{ "Vsm" },
            org::FeatureDomainIdentifier{ "Builtin::FeatureDomains::Shadows" });
        org::FeatureDomainRegistry::Get().RegisterResourceDomain(org::ResourceIdentifier{ "Builtin::GTAO" },
            org::FeatureDomainIdentifier{ "Builtin::FeatureDomains::GTAO" });
        // ORG builds no pipelines: BasicRenderer's library builds the ones passes declare by description.
        auto pipelineLibrary = std::make_shared<br::PipelineLibrary>(tasks, CreateOrgPipelineCompiler());
        pipelineLibrary->RegisterDevice(org::DeviceInstanceId::Primary, DeviceManager::GetInstance().GetBackend(),
            DeviceManager::GetInstance().GetDevice());
        if (DeviceManager::GetInstance().IsMultiRHIEnabled()) {
            pipelineLibrary->RegisterDevice(org::DeviceInstanceId{1}, DeviceManager::GetInstance().GetPeerBackend(),
                DeviceManager::GetInstance().GetPeerDevice());
        }
        PSOManager::GetInstance().SetPipelineLibrary(std::move(pipelineLibrary));
    }
    org::TrackedEntityToken::Hooks trackedEntityHooks{};
    trackedEntityHooks.createEntity = [](flecs::entity existing) {
            auto& ecsManager = RendererECSManager::GetInstance();
            if (!ecsManager.IsAlive()) {
                return org::TrackedEntityToken{};
            }

            org::TrackedEntityToken token = org::TrackedEntityToken::CreateDeferred();
            const flecs::entity_t existingId = existing.id();
            auto deferredState = token.deferredState;
            ecsManager.EnqueueDeferredWorldOperation([deferredState, existingId](flecs::world& world) mutable {
                std::vector<std::function<void(flecs::entity)>> pendingOps;
                bool destroyRequested = false;
                flecs::entity entity = existingId != 0 ? flecs::entity{ world, existingId } : flecs::entity{};
                if (!entity.is_alive()) {
                    entity = world.entity();
                }

                if (!org::TrackedEntityToken::ResolveDeferredState(
                    deferredState,
                    world,
                    entity.id(),
                    pendingOps,
                    destroyRequested)) {
                    if (entity.is_alive()) {
                        entity.destruct();
                    }
                    org::TrackedEntityToken::MarkDeferredStateDestroyed(deferredState);
                    return;
                }

                for (auto& op : pendingOps) {
                    op(entity);
                }

                if (destroyRequested && entity.is_alive()) {
                    entity.destruct();
                    org::TrackedEntityToken::MarkDeferredStateDestroyed(deferredState);
                }
            });
            return std::move(token);
        };
    trackedEntityHooks.isRuntimeAlive = []() {
        return RendererECSManager::GetInstance().IsAlive();
    };
    trackedEntityHooks.isMainThread = []() {
        return RendererECSManager::GetInstance().IsMainThread();
    };
    trackedEntityHooks.enqueueAttachBundle = [](flecs::entity_t id, org::EntityComponentBundle bundle) {
        auto& ecsManager = RendererECSManager::GetInstance();
        if (!ecsManager.IsAlive()) {
            return;
        }

        ecsManager.EnqueueDeferredWorldOperation([id, bundle = std::move(bundle)](flecs::world& world) mutable {
            flecs::entity entity{ world, id };
            if (entity.is_alive()) {
                bundle.ApplyTo(entity);
            }
        });
    };
    trackedEntityHooks.destroyEntity = [](flecs::world& world, flecs::entity_t id) {
        auto& ecsManager = RendererECSManager::GetInstance();
        if (!ecsManager.IsAlive()) {
            return;
        }

        if (!ecsManager.IsMainThread()) {
            ecsManager.EnqueueDeferredWorldOperation([id](flecs::world& deferredWorld) {
                flecs::entity entity{ deferredWorld, id };
                if (entity.is_alive()) {
                    entity.destruct();
                }
            });
            return;
        }

        flecs::entity entity{ world, id };
        if (entity.is_alive()) {
            entity.destruct();
        }
    };
    org::TrackedEntityToken::SetHooks(std::move(trackedEntityHooks));

    org::Resource::ECSEntityHooks resourceEntityHooks{};
    resourceEntityHooks.createEntity = []() -> org::Resource::ECSEntityHandle {
		auto& ecsManager = RendererECSManager::GetInstance();
		if (!ecsManager.IsAlive()) {
			return {};
		}

		// Under the build check, as if on the build's own thread (RendererECSManager::ScopedBuildWorldAccessCheck).
		if (!ecsManager.IsMainThread() || RendererECSManager::BuildWorldAccessCheckActive()) {
			auto handle = org::Resource::ECSEntityHandle::CreateDeferred();
                auto deferredState = handle.deferredState;
                ecsManager.EnqueueDeferredWorldOperation([deferredState](flecs::world& world) mutable {
					flecs::entity entity = world.entity();
                    org::Resource::ECSEntityHandle deferredHandle;
                    deferredHandle.deferredState = deferredState;
                    if (!deferredHandle.Resolve(world, entity.id())) {
                        deferredHandle.MarkDestroyed();
					}
				});
                return std::move(handle);
        }

        auto& world = RendererECSManager::GetInstance().GetWorld();
        auto entity = world.entity();
        org::Resource::ECSEntityHandle handle{};
        handle.world = &world;
        handle.id = entity.id();
        return handle;
    };
    resourceEntityHooks.destroyEntity = [](const org::Resource::ECSEntityHandle& handle) {
        auto& ecsManager = RendererECSManager::GetInstance();
        if (!ecsManager.IsAlive()) {
            return;
        }

        if (ecsManager.IsMainThread()) {
            flecs::world* world = nullptr;
            flecs::entity_t id = 0;
            if (handle.TryGetResolved(world, id)) {
                flecs::entity entity{ *world, id };
                if (entity.is_alive()) {
                    entity.destruct();
                }
            }
            handle.MarkDestroyed();
            return;
        }

        handle.RequestDestroy();
            auto deferredState = handle.deferredState;
            ecsManager.EnqueueDeferredWorldOperation([deferredState](flecs::world&) mutable {
                org::Resource::ECSEntityHandle deferredHandle;
                deferredHandle.deferredState = deferredState;
				flecs::world* world = nullptr;
				flecs::entity_t id = 0;
                if (!deferredHandle.TryGetResolved(world, id)) {
					return;
				}

				flecs::entity entity{ *world, id };
				if (entity.is_alive()) {
					entity.destruct();
				}
                deferredHandle.MarkDestroyed();
			});
	};
    resourceEntityHooks.isRuntimeAlive = []() {
        return RendererECSManager::GetInstance().IsAlive();
    };
    org::Resource::SetEntityHooks(std::move(resourceEntityHooks));

    if (!m_frameHost) {
        // One host for the frame graph. It builds graphs only when the renderer asks (ConsolidateFrameGraph), never inline in a
        // frame, and paces its runs against framesInFlight.
        org::GraphHost::Desc hostDesc{};
        hostDesc.runtime = m_orgRuntime;
        hostDesc.framesInFlight = m_numFramesInFlight;
        // M4 step 6: Visibility, Shading, Post and Overlay each in a host epoch's graph of its own, executed in that order every
        // frame.
        hostDesc.epochOrder = {kUploadEpoch};
        for (const auto host : br::render::FrameHostEpochs()) hostDesc.epochOrder.push_back(host);
        // A replaced graph is destroyed on the runtime's deleter thread, not in a frame (M4 step 2): about 10 ms in raster.
        hostDesc.destroyRetiredGraphsDetached = true;
        // ORG's frame placement (M4, decision D2): it places every epoch's transients from the frame's usage summaries, so a
        // resource several epochs share is placed once over its whole span. The renderer builds its epochs itself, so it rebuilds
        // the graphs whose placements went stale (ConsolidateFrameGraph).
        hostDesc.reportStaleAliasPlacements = true;
        // M7 step 5: the frame's epochs are submitted on the host's submission thread (O-M7-1), external client submissions made
        // meanwhile queue behind them (O-M7-3), seals are queued, and the present runs there too (EnqueuePresent). A swapchain
        // resize at an attach is made in the present (RendererResources).
        hostDesc.submissionThread = true;
        hostDesc.queuedSeals = true;
        hostDesc.executeOnSubmissionThread = true;
        m_presentShared = std::make_unique<PresentShared>();
        m_frameHost = std::make_unique<org::GraphHost>(std::move(hostDesc));
        // Device-wide waits made on other threads (MaterialTextureTransferService's failure path) drain the thread first.
        DeviceManager::GetInstance().SetSubmissionDrain([host = m_frameHost.get()](const char* why) { host->DrainSubmissions(why); });
        m_frameHost->SetExplicitBuilds(true);
#if BASICRENDERER_ENABLE_NVPERF
        // NVPerf's per-pass ranges. The persistent executor records them from the host's callbacks and never reads the execution
        // context's hooks. They record nothing while no capture runs.
        m_frameHost->SetGpuPassRangeCallbacks(
            [backend = m_orgRuntime->Backend()](rhi::CommandList commandList, rhi::Queue queue, const char* queueName, const char* passName) {
                br::telemetry::nvperf::BeginPassRange(backend, commandList, queue, queueName, passName);
            },
            [backend = m_orgRuntime->Backend()](rhi::CommandList commandList, rhi::Queue queue) {
                br::telemetry::nvperf::EndPassRange(backend, commandList, queue);
            });
#endif
        // M6 step 3: kept recordings for the frame's synchronous epochs (GraphHost::SetKeptEpochs). Visibility, Shading and Post keep
        // theirs; Overlay records every frame (the menu changes every frame). A run submits its copy's kept recording while it is
        // current, and records and keeps a new one otherwise. Until passes report revisions (M6 steps 4 on) every recording is
        // uncheckable, so nothing is reused. Passes recorded at execution are recorded inline, at each submission. Kept lists
        // carry their own pass timestamps. BASICRENDERER_KEPT_RECORDINGS=0 turns keeping off; so does an NVPerf capture
        // (BASICRENDERER_NVPERF_CAPTURE), whose pass ranges are recorded into the lists.
        m_frameHost->SetInlineAtExecution(true);
        if (!br::runtime::renderer_settings::ReadFalsyEnvironmentFlag("BASICRENDERER_KEPT_RECORDINGS")
            && !br::runtime::renderer_settings::ReadTruthyEnvironmentFlag("BASICRENDERER_NVPERF_CAPTURE")) {
            std::vector<uint32_t> kept;
            const uint32_t overlay = br::render::HostEpochOf(br::render::kOverlayEpoch);
            for (const auto host : br::render::FrameHostEpochs())
                if (host != overlay) kept.push_back(host);
            m_frameHost->SetKeptEpochs(std::move(kept));
            m_frameHost->SetRecordingTimestamps(true);
            // M6 step 7, batch reuse (O-M6-6): each batch of a kept recording is checked on its own, so an epoch with passes that
            // report no revision yet (Visibility, until it converts) still submits its other batches again and records only the
            // batches with such passes.
            m_frameHost->SetKeptBatchReuse(true);
            spdlog::info("Renderer: kept recordings on for {} host epoch(s) (BASICRENDERER_KEPT_RECORDINGS), batch reuse on",
                m_frameHost->KeptEpochs().size());
            // M6 step 4, the revision audit (O-M6-7; decision D7: off unless set): BASICRENDERER_KEPT_RECORDING_AUDIT=N prepares a
            // kept epoch anyway at every N-th reuse of a copy and reports the passes whose frame data differs while their revision
            // is the same (the 600-frame log's "kept recording audit" line, renderer.revisions' recordings.audit).
            if (const char* audit = std::getenv("BASICRENDERER_KEPT_RECORDING_AUDIT"); audit && *audit) {
                const auto every = static_cast<uint32_t>(std::strtoul(audit, nullptr, 10));
                m_frameHost->SetKeptRecordingAudit(every);
                if (every) spdlog::info("Renderer: kept recording audit every {} reuses of a copy (BASICRENDERER_KEPT_RECORDING_AUDIT)", every);
            }
        }
        // Pass timestamps per retired run: with several epochs a frame, only the host knows which run index a completion read.
        m_frameHost->SetCompletedFrameCallback([this](uint64_t hostFrame, const org::runtime::IStatisticsService& stats) {
            OnFrameHostRunCompleted(hostFrame, stats);
        });
        {
            // The frame's host epochs in frame order: each graph's uses count at its position, so a transient two epochs use
            // is placed over the span between them and keeps its contents from the writing epoch to the reading one.
            std::vector<org::GraphHost::FramePosition> positions;
            for (const auto host : br::render::FrameHostEpochs())
                positions.push_back({ host, static_cast<uint32_t>(positions.size()), false });
            m_frameHost->SetFramePositions(std::move(positions));
            org::GraphHost::FramePlacementSettings placement;
            placement.enabled = true;
            placement.logLifetimes = br::runtime::renderer_settings::ReadTruthyEnvironmentFlag("BASICRENDERER_FRAME_PLACEMENT_LOG");
            // The host proposes layouts; the renderer builds the epochs one changes for it and attaches them together
            // (AdoptFramePlacement, FinishFrameBuild).
            m_frameHost->SetFramePlacement(placement);
        }
        // A failure of the attached graph's preparation, handed over by PollEpochFailures (ConsolidateFrameGraph). A build's own
        // failure comes back with its graph (BuildEpochGraph), not through here.
        m_frameHost->SetEpochFailedCallback([this](const org::GraphHost::EpochFailure& failure) {
            ++m_graphBuildStats.epochFailures;
            m_graphBuildStats.lastEpochFailure = failure.error;
            spdlog::error("Renderer: frame graph host epoch {} failed (build {}; {}): {}", failure.epoch, failure.buildGeneration,
                failure.keptGraph ? "its previous graph is kept" : "it runs nothing until it is built again", failure.error);
        });
        // M3 step 9: frame graphs are built on a thread of their own while the attached one keeps rendering.
        // BASICRENDERER_SYNC_FRAME_BUILD=1 builds them on the render thread, the same way, for debugging.
        if (!br::runtime::renderer_settings::ReadTruthyEnvironmentFlag("BASICRENDERER_SYNC_FRAME_BUILD")) {
            m_frameBuildWorker = std::make_unique<br::render::FrameBuildWorker>([this](br::render::FrameBuildJob& job) { RunFrameBuild(job); });
        } else {
            spdlog::warn("Renderer: BASICRENDERER_SYNC_FRAME_BUILD: frame graphs are built on the render thread");
        }
        if (DeviceManager::GetInstance().IsMultiRHIEnabled()) {
            spdlog::warn("Renderer: the frame graph host builds for the primary device only; peer-device passes run there");
        }
    }

    if (auto* uploadService = m_orgRuntime->Uploads().get()) {
            uploadService->Initialize();
            uploadService->SetOwnerThread();
    }
    if (!m_uploadPolicyService) {
        m_uploadPolicyService = org::runtime::CreateDefaultUploadPolicyService(m_orgRuntime->Uploads());
    }
    if (m_uploadPolicyService) {
        m_uploadPolicyService->Initialize();
        org::runtime::SetActiveUploadPolicyService(m_uploadPolicyService.get());
    }
    if (auto* descriptorService = m_orgRuntime->Descriptors().get()) {
        descriptorService->Initialize();
    }
    ::ResourceManager::GetInstance().Initialize(m_orgRuntime->Uploads());
    TaskSchedulerManager::GetInstance().Initialize();
    m_rendererStateCommitScope = TaskSchedulerManager::GetInstance().CreateScope(
        "RendererStateCommitCleanup");
    m_presentationTailScope = TaskSchedulerManager::GetInstance().CreateScope(
        "RendererPresentationTail");
    m_versionedBuffers = std::make_shared<br::render::VersionedBufferRuntime>(m_numFramesInFlight);
    m_asyncStateGraph = std::make_unique<br::render::AsyncStateGraph>(
        TaskSchedulerManager::GetInstance(), "RendererStateGraph", m_versionedBuffers);
    // The renderer thread observes published leases only; any graph lock it
    // takes is a design regression and is counted (SARP.AsyncStateGraph.OwnerThreadLocks).
    m_asyncStateGraph->SetOwnerThread();
    if (m_pendingAsyncStateGraphTrace) {
        m_asyncStateGraph->StartTrace(*m_pendingAsyncStateGraphTrace);
    }
    m_rendererStatePublisher = std::make_unique<br::render::RendererStatePublisher>(m_numFramesInFlight, m_versionedBuffers);
    if (const auto* persistent = std::getenv("SARP_PERSISTENT_PUBLICATIONS"); persistent && persistent[0] == '1') {
        m_rendererStatePublisher->SetExecutablePreparation(br::render::PreparePersistentRendererPublication);
        spdlog::info("Persistent material/geometry publication preparation enabled; pass execution remains transitional");
    }
    // A preparation is publication work: frames wait for it. As Background work in the serialized RendererState domain it ran
    // only when no deferred commit was queued, or after 2 s, behind the preparations it superseded. At startup each Update
    // spin queued a deferred commit (4-15 ms each) and a new patch, which cancelled the queued one before it started: no
    // patch with the material, light or pose root ever started (the start stall, M8 step 3). The publication class runs
    // ahead of those commits, and its own key keeps it FIFO only among preparations.
    m_rendererStatePublisher->SetPreparationScheduler([scope = m_rendererStateCommitScope](std::function<void()>&& work) {
        constexpr br::TaskTraceMetadata kPublicationPreparation{
            .admissionKey = 0x5055424c50524550ull, .workClass = 0, .admissionGroup = br::render::RendererArtifactScheduling::admissionGroup };
        return TaskSchedulerManager::GetInstance().Submit(scope, TaskLane::Streaming, TaskDomain::RendererState,
            "PublicationBindingBundles", [work = std::move(work)](const br::TaskContext& context) mutable {
                auto operation = std::move(work);
                if (!context.StopRequested()) operation();
            }, kPublicationPreparation);
    });
    br::render::PublishedStateSource::SetProcessSource(m_rendererStatePublisher->ResourceSource());
    m_rendererStateRequests = std::make_unique<br::render::RendererStateRequestService>(
        *m_asyncStateGraph, *m_rendererStatePublisher);
    br::render::RegisterIndirectStateProducer(*m_asyncStateGraph);
    br::render::RegisterMaterialStateProducer(*m_asyncStateGraph);
	br::render::RegisterTexturePipelineProducers(*m_asyncStateGraph);
	br::render::RegisterTextureBindingProducer(*m_asyncStateGraph);
	br::render::RegisterTextureDisplayGateProducer(*m_asyncStateGraph);
	br::render::RegisterTerrainStateProducer(*m_asyncStateGraph);
    br::render::RegisterVersionedGpuBufferProducer(*m_asyncStateGraph);
	br::render::RegisterTextureImageTableProducer(*m_asyncStateGraph);
    br::render::RegisterObjectBufferStateProducer(*m_asyncStateGraph);
    br::render::RegisterGeometryCoverageGateProducer(*m_asyncStateGraph);
    br::render::RegisterCLodResidencyStorageProducers(*m_asyncStateGraph);
    br::render::RegisterGeometryBufferStateProducer(*m_asyncStateGraph);
    br::render::RegisterStaticStateProducers(*m_asyncStateGraph);
    br::render::RegisterGeometryResidencyStateProducer(*m_asyncStateGraph);
	br::render::RegisterViewStateProducer(*m_asyncStateGraph);
	br::render::RegisterPoseStateProducer(*m_asyncStateGraph);
	br::render::RegisterLightStateProducer(*m_asyncStateGraph);
    br::render::RegisterModulePublicationProducer(*m_asyncStateGraph);
    // Before the material manager, whose program table registers its storage families at construction.
    m_modulePublications = std::make_shared<br::render::BrModulePublicationService>(*m_rendererStateRequests,
        m_frameHost ? m_orgRuntime->Uploads() : nullptr, br::render::BrModulePublicationService::Config{});
    br::render::SetModulePublicationService(m_modulePublications);
    m_asyncStateGraph->SetReadyCallback([this](const br::render::ArtifactSnapshot& artifact) {
        if (m_rendererStateRequests) m_rendererStateRequests->OnArtifactReady(artifact);
    });
    m_rendererStatePublisher->SetCandidateRejectedCallback([this](std::uint64_t epoch) {
        if (m_rendererStateRequests) m_rendererStateRequests->OnCandidateRejected(epoch);
    });
    org::SetAsyncBufferBackingResizeScheduler([](std::string taskName, std::function<void()>&& task) {
        return TaskSchedulerManager::GetInstance().Submit(
            TaskLane::Background, TaskDomain::Cleanup, taskName, std::move(task));
    });
    spdlog::info("Renderer initialization: initializing PSO manager");
    PSOManager::GetInstance().initialize();
	spdlog::info("Renderer initialization: initializing command signatures");
	CommandSignatureManager::GetInstance().Initialize();
    spdlog::info("Renderer initialization: command signatures initialized");
    ProbeGraphicsCommandListCreation(DeviceManager::GetInstance().GetDevice(), "after PSO and command signatures");
    spdlog::info("Renderer initialization: initializing menu");
    Menu::GetInstance().Initialize(hwnd, m_swapChain.Get());
    spdlog::info("Renderer initialization: menu initialized");
    m_readbackCaptures = std::make_shared<br::FrameReadbackCaptures>();
    m_pReadbackManager = std::make_unique<br::ReadbackManager>();
    
    m_pReadbackManager->Initialize(m_legacyReadbackFence.Get());
    if (auto* statisticsService = m_orgRuntime->Statistics().get()) {
        statisticsService->Initialize();
    }

    spdlog::info("Renderer initialization: initializing upscaling managers");
    {
        // The first upscaler configuration (M5 step 3). Streamline refuses to allocate a feature before the first frame, so this one's
        // is made at its first evaluation; later ones ahead of their attach. SSSR contexts are made by the builds that use them.
        auto& upscaling = UpscalingManager::GetInstance();
        upscaling.MakeCurrent(upscaling.Prepare(upscaling.MakeRequest(RayReconstructionGuidesForNextBuild(),
            SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("outputResolution")())));
    }
    ProbeGraphicsCommandListCreation(DeviceManager::GetInstance().GetDevice(), "after UpscalingManager::Setup");

    {
        // The first size's objects are current at once: nothing renders yet.
        const auto resolution = BuildResolution();
        SwitchResolutionObjects(CreateTextures(resolution.render, resolution.output));
    }
    ProbeGraphicsCommandListCreation(DeviceManager::GetInstance().GetDevice(), "after CreateTextures");

    // Initialize GPU resource managers
    m_pLightManager = LightManager::CreateUnique();
    m_pMeshManager = MeshManager::CreateUnique();
	m_pMeshManager->SetRendererStateServices(
		m_rendererStateRequests.get(),
		m_frameHost ? m_orgRuntime->Uploads() : nullptr,
		m_numFramesInFlight);
	m_pObjectManager = ObjectManager::CreateUnique();
	m_pObjectManager->SetRendererStateServices(
		m_rendererStateRequests.get(),
		m_frameHost ? m_orgRuntime->Uploads() : nullptr,
		m_numFramesInFlight);
	// Static draw-record roots publish only with a Geometry root covering the
	// mesh templates they reference (see ObjectManager::SetGeometryCoverageSource).
	m_pObjectManager->SetGeometryCoverageSource([meshes = m_pMeshManager.get()] {
		return meshes->GeometryMutationSequence();
	});
	m_pIndirectCommandBufferManager = IndirectCommandBufferManager::CreateUnique();
	m_pViewManager = ViewManager::CreateUnique();
	m_pEnvironmentManager = EnvironmentManager::CreateUnique(m_orgRuntime->Uploads());
	m_pEnvironmentManager->SetWorkServices(m_environmentWorkServices);
	m_environmentJobs = std::make_unique<br::render::EnvironmentJobGraph>(m_orgRuntime, m_environmentWorkServices,
		m_pEnvironmentManager->ProvideResource(Builtin::Environment::IrradianceSHBuffer), m_numFramesInFlight);
    CreateDefaultEnvironmentResources();
    m_pEnvironmentManager->SetRequestReadbackFn([this](std::shared_ptr<org::PixelBuffer> texture, std::wstring outputFile, std::function<void()> callback, bool cubemap) {
        if (!m_pReadbackManager) {
            return;
        }

        m_pReadbackManager->RequestReadback(std::move(texture), std::move(outputFile), std::move(callback), cubemap);
    });
	m_pMaterialManager = MaterialManager::CreateUnique();
	// Culling reads a material's displacement bound from the mesh templates; a Geometry root publishes the rows it changed.
	m_pMaterialManager->SetDisplacementBoundsObserver(
		[meshes = m_pMeshManager.get(), objects = m_pObjectManager.get()](std::span<const std::pair<uint32_t, float>> bounds) {
			if (meshes->SetMaterialDisplacementBounds(bounds)) objects->RequireGeometryCoverage();
		});
	// The mesh manager stops its background work before the object manager goes.
	m_pMeshManager->SetPartsAttachedObserver([objects = m_pObjectManager.get()] { objects->RequireGeometryCoverage(); });
	br::render::RegisterBrTerrainOverlaySource(); // OP7.4: costs nothing until an object opts in
	br::render::RegisterMaterialRowProducer(*m_asyncStateGraph);
	br::render::RegisterMaterialUsageBatchProducer(*m_asyncStateGraph);
    m_pMaterialManager->SetRendererStateServices(
        m_rendererStateRequests.get(),
        m_frameHost ? m_orgRuntime->Uploads() : nullptr);
    m_pMaterialManager->SetDescriptorService(m_orgRuntime->Descriptors());
    m_pMaterialManager->SetRequestTextureReadbackFn(
        [this](std::shared_ptr<org::PixelBuffer> texture, std::wstring outputFile, std::function<void()> callback) {
            if (m_pMaterialManager &&
                m_pMaterialManager->RequestExternalMaterialTextureReadback(
                    texture, outputFile, callback)) {
                return;
            }
            if (!m_pReadbackManager) {
                return;
            }
            m_pReadbackManager->RequestReadback(
                std::move(texture),
                std::move(outputFile),
                std::move(callback),
                false);
        });
    m_pTerrainManager = TerrainManager::CreateUnique();
    m_lensManager = std::make_shared<br::lens::LensManager>(m_rendererStateRequests.get(), m_orgRuntime->Uploads());
    m_ghostFlareManager = std::make_shared<br::lens::GhostFlareManager>(m_rendererStateRequests.get(), m_orgRuntime->Uploads(), m_lensManager);
	m_pTerrainManager->SetRendererStateServices(
		m_rendererStateRequests.get(),
		m_frameHost ? m_orgRuntime->Uploads() : nullptr,
		m_frameHost ? m_orgRuntime->Descriptors() : nullptr);
	//ResourceManager::GetInstance().SetEnvironmentBufferDescriptorIndex(m_pEnvironmentManager->GetEnvironmentBufferSRVDescriptorIndex());
	m_pLightManager->SetShadowViewService(m_pViewManager.get());
	m_pViewManager->SetEvents({
        .onCreated = [this](const View& view) {
            m_pIndirectCommandBufferManager->CreateBuffersForView(
                view.id, view.flags.primaryCamera);
        },
        .onDestroyed = [this](uint64_t viewID) {
            m_pIndirectCommandBufferManager->UnregisterBuffers(viewID);
        },
    });
    m_pMeshManager->SetViewManager(m_pViewManager.get());
	m_pIndirectCommandBufferManager->AttachActiveDrawSource(*m_pObjectManager);
	const auto transientWindMatrixCapacity = std::clamp(
		SettingsManager::GetInstance().getSettingGetter<std::uint32_t>(
			ProceduralWindTransientBoneCapacitySettingName)(),
		1024u, 1048576u);
	m_pSkeletonManager = SkeletonManager::CreateShared(
		m_orgRuntime->Uploads(), transientWindMatrixCapacity);
	m_pMeshManager->SetSkeletonManager(m_pSkeletonManager.get());
	m_sceneRetirements = std::make_shared<br::render::SceneRetirementQueue>();
	m_poseInstanceRegistrationService.Configure(m_pSkeletonManager.get(), m_sceneRetirements);
	m_sceneRenderableResidencyService.Configure(m_pMeshManager.get(), m_pMaterialManager.get(), m_sceneRetirements);
    const auto makeFrameTableFamily = [this](std::uint64_t id, const char* name,
        std::uint32_t stride, br::render::PublishedFragmentKind owner,
        std::uint64_t variant, bool unorderedAccess = false) {
        return std::make_unique<br::render::VersionedBufferFamily>(*m_versionedBuffers,
            br::render::VersionedBufferFamily::Config{
                { br::render::ArtifactKind::BufferVersion, id, 0 }, name, stride,
                unorderedAccess, false, owner,
                br::render::PublishedResourceUsage::ShaderResource, variant, false });
    };
    constexpr std::array<std::uint64_t, br::render::LightTableFamilyCount> lightVariants{
        br::render::LightInfoTableVariant, br::render::LightDirectionalViewTableVariant,
        br::render::LightActiveIndexTableVariant };
    constexpr std::array<std::uint32_t, br::render::LightTableFamilyCount> lightStrides{
        sizeof(LightInfo), sizeof(std::uint32_t), sizeof(std::uint32_t) };
    for (std::size_t i = 0; i < m_lightTableFamilies.size(); ++i)
        m_lightTableFamilies[i] = makeFrameTableFamily(110 + i, "LightFrameTable", lightStrides[i],
            br::render::PublishedFragmentKind::Lights, lightVariants[i]);
    constexpr std::array<std::uint64_t, 4> poseVariants{
        br::render::PoseInverseBindTableVariant, br::render::PoseBoneTransformTableVariant,
        br::render::PoseInverseSkinTableVariant, br::render::PoseInstanceInfoTableVariant };
    constexpr std::array<std::uint32_t, 4> poseStrides{
        sizeof(DirectX::XMMATRIX), sizeof(DirectX::XMMATRIX), sizeof(DirectX::XMMATRIX),
        sizeof(SkinningInstanceGPUInfo) };
    // Inverse-bind matrices are immutable pose source data. The remaining
    // tables are GPU-written frame outputs (including procedural wind) and
    // cannot be republished from their CPU shadows; they stay owned by the
    // palette service until slot-local palette outputs are introduced.
    m_poseTableFamilies[0] = makeFrameTableFamily(120, "PoseInverseBindTable", poseStrides[0],
        br::render::PublishedFragmentKind::Poses, poseVariants[0]);
    m_pSkeletonManager->SetInverseBindBackingPool(m_poseTableFamilies[0]->Configuration().pool);
    m_lightTableRetry = std::make_unique<br::render::StateBuildRetry>();
    m_poseStateRetry = std::make_unique<br::render::StateBuildRetry>();
    m_pTextureFactory = TextureFactory::CreateUnique(m_orgRuntime->Uploads());
    m_textureJobs = std::make_unique<br::render::TextureJobGraph>(m_orgRuntime, *m_pTextureFactory, m_numFramesInFlight);
    m_pTextureFactory->SetJobUploadService(m_textureJobs->Uploads());
    // The materials module, as soon as its texture service can make its lookup tables (on this thread) and before the material
    // manager commits a bin: its classification buffers hold the bins, and a material state publishes no more than they hold.
    br::SetModuleTextureFactory(m_pTextureFactory.get());
    m_materialsModule = br::render::CreateBrMaterialsModule();
    m_frameTransients = std::make_shared<org::services::FrameTransients>();
    if (m_pMaterialManager) m_pMaterialManager->SetMaterialsModule(m_materialsModule);
    m_textureJobs->StartSelfTestIfRequested();
    m_clodRayTracingSystem = org::clod::CreateCLodRayTracingSystem();
    m_pEnvironmentManager->SetBc6hCompressor([factory = m_pTextureFactory.get()](std::shared_ptr<TextureSourceData> source,
        std::string name, std::function<void(std::shared_ptr<TextureSourceData>)> done) {
        return factory->SubmitBC6HCompressionJob(std::move(source), std::move(name), std::move(done));
    });
    // Only after an environment's first launch: later ones load the BC6H cache before the graph is built.
    m_pEnvironmentManager->SetPrefilteredCubemapReplacedFn([this](const Environment* environment) {
        if (m_currentEnvironment && m_currentEnvironment.get() == environment) RequestGraphRebuild("environment prefiltered cubemap replaced");
    });
    // A graph built while the environment loaded registered the blank cubemaps. The passes that sample by index follow the
    // environment's entry; screen-space reflections alone hand the registered cubemap to their SDK.
    m_pEnvironmentManager->SetEnvironmentLoadedFn([this](const Environment* environment) {
        if (m_screenSpaceReflections && m_currentEnvironment.get() == environment &&
            !m_pipelineRecipe.Bindings().Contains(Builtin::Environment::CurrentPrefilteredCubemap)) {
            RequestGraphRebuild("environment loaded, for screen-space reflections", br::render::HostEpochMaskOf({ br::render::kShadingEpoch }));
        }
    });
    if (m_frameHost) {
        m_pTextureFactory->SetReadbackService(m_readbackCaptures);
    }
	if (m_pMaterialManager) {
		m_pMaterialManager->InitializeTextureStreaming(*m_pTextureFactory, m_numFramesInFlight);
	}

    CreateGlobalResources();
    ProbeGraphicsCommandListCreation(DeviceManager::GetInstance().GetDevice(), "after CreateGlobalResources");

    m_sceneAssetRequestService.Configure(
        m_pTextureFactory.get(), m_pTerrainManager.get(), m_pMaterialManager.get());
	m_staticWorkloadRequestService.Configure(m_pIndirectCommandBufferManager.get());
	m_staticObjectRequestService.Configure(m_pObjectManager.get());
	m_staticGeometryRequestService.Configure(m_pMeshManager.get());
    m_staticMaterialRequestService.Configure(m_pMaterialManager.get());
    m_sceneSourceStateStore.Configure(
        RendererECSManager::GetInstance().GetWorld(),
        RendererECSManager::GetInstance().GetRenderPhaseEntities());
    m_sceneEntityMaterializationService.Configure(
        m_pObjectManager.get(), m_pViewManager.get(), m_pLightManager.get(),
        std::addressof(m_sceneRenderableResidencyService));
    m_sceneIngestionServices = {
        .source = std::addressof(m_sceneSourceStateStore),
        .sceneEntities = std::addressof(m_sceneEntityMaterializationService),
        .poseInstances = std::addressof(m_poseInstanceRegistrationService),
        .renderables = std::addressof(m_sceneRenderableResidencyService),
        .shaderVariants = std::addressof(m_shaderVariantRequestService),
        .execution = {
            .stateRequests = m_rendererStateRequests.get(),
			.generation = std::make_shared<br::render::ArtifactExecutionAccess::Generation>(
				m_frameHost ? m_orgRuntime->Uploads() : nullptr,
				m_frameHost ? m_orgRuntime->Descriptors() : nullptr) },
		.sceneAssetRequests = std::addressof(m_sceneAssetRequestService),
		.geometryRequests = std::addressof(m_staticGeometryRequestService),
		.materialRequests = std::addressof(m_staticMaterialRequestService),
		.objectRequests = std::addressof(m_staticObjectRequestService),
		.workloadRequests = std::addressof(m_staticWorkloadRequestService)
    };
    m_pIndirectCommandBufferManager->SetRendererStateServices(
        m_rendererStateRequests.get(),
        m_frameHost ? m_orgRuntime->Uploads() : nullptr);

    m_warnedNullScene = false;
    m_warnedMissingPrimaryCamera = false;
    m_warnedUsingFallbackEnvironment = false;

	m_isInitialized = true;
}


void Renderer::WaitForFrame(uint8_t currentFrameIndex) {
	// Wait until the GPU has completed commands up to this fence point.
	auto device = DeviceManager::GetInstance().GetDevice();
	auto completedValue = m_frameFence->GetCompletedValue();
    const UINT64 targetValue = m_frameFenceValues[currentFrameIndex];
    if (completedValue < targetValue) {
        spdlog::trace(
            "Renderer::WaitForFrame waiting frameIndex={} target={} completed={}",
            currentFrameIndex,
            targetValue,
            completedValue);
        uint32_t waitTimeouts = 0u;
        while (completedValue < targetValue) {
            const bool nvperfCaptureServiced = br::telemetry::nvperf::ServicePendingGpuOperations();
            const rhi::Result waitResult = m_frameFence->HostWait(targetValue, nvperfCaptureServiced ? 100 : 1000);
            completedValue = m_frameFence->GetCompletedValue();
            if (waitResult != rhi::Result::WaitTimeout) {
                if (waitResult != rhi::Result::Ok) {
                    spdlog::warn(
                        "Renderer::WaitForFrame wait failed frameIndex={} target={} completed={} result={}",
                        currentFrameIndex,
                        targetValue,
                        completedValue,
                        rhi::ResultName(waitResult));
                }
                break;
            }
            ++waitTimeouts;
            if (waitTimeouts == 5u || waitTimeouts == 30u || (waitTimeouts % 60u) == 0u) {
                spdlog::warn(
                    "Renderer::WaitForFrame timed out frameIndex={} target={} completed={} waitTimeouts={}",
                    currentFrameIndex,
                    targetValue,
                    completedValue,
                    waitTimeouts);
                // Where the GPU stopped: each graph queue's submitted and completed values.
                if (waitTimeouts == 5u && currentRenderGraph) {
                    auto& queues = currentRenderGraph->GetQueueRegistry();
                    for (size_t slot = 0; slot < queues.SlotCount(); ++slot) {
                        const auto index = static_cast<org::QueueSlotIndex>(static_cast<uint8_t>(slot));
                        const auto next = queues.GetCurrentFenceValue(index);
                        spdlog::warn("Renderer::WaitForFrame queue slot {} kind={} device={} submitted={} completed={}", slot,
                            static_cast<uint32_t>(queues.GetKind(index)), static_cast<uint32_t>(static_cast<uint8_t>(queues.GetBackendInstance(index))),
                            next ? next - 1 : 0, queues.GetFence(index).GetCompletedValue());
                    }
                    // What each queue waits on: every timeline's recent signals and waits, and each queue's last submissions
                    // (those need BASICRHI_DX12_SUBMIT_LOG=1).
                    rhi::dx12::DumpTimelineHistories(device);
                }
            }
        }
        spdlog::debug(
            "Renderer::WaitForFrame completed frameIndex={} target={} completed={}",
            currentFrameIndex,
            targetValue,
            m_frameFence->GetCompletedValue());
    }
}

Renderer::~Renderer() {
    // Resources unregister from this process-global service during member
    // destruction. Clear the slot before the service member itself is
    // destroyed so exception unwinding cannot call through a dangling pointer.
    org::runtime::SetActiveUploadPolicyService(nullptr);
    // Unwinding without Cleanup: the graph's tasks use the request service and the managers, so they are joined before any
    // member is destroyed.
    if (m_rendererStateRequests) m_rendererStateRequests->Stop();
    if (m_asyncStateGraph) m_asyncStateGraph->Shutdown();
}

Renderer::Renderer() = default;
