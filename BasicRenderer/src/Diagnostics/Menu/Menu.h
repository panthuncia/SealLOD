#pragma once

#include <directx/d3d12.h>
#include <rhi.h>
#include <rhi_interop_dx12.h>
#include <rhi_imgui_widgets.h>
#include <memory>
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx12.h>
#if BASICRHI_ENABLE_VULKAN && __has_include(<imgui_impl_vulkan.h>) && __has_include(<vulkan/vulkan.h>)
#define BASICRENDERER_HAS_IMGUI_VULKAN 1
#ifndef IMGUI_IMPL_VULKAN_NO_PROTOTYPES
#define IMGUI_IMPL_VULKAN_NO_PROTOTYPES 1
#endif
#include <imgui_impl_vulkan.h>
#include <volk.h>
#include <rhi_interop_vulkan.h>
#else
#define BASICRENDERER_HAS_IMGUI_VULKAN 0
#endif
#include <implot.h>
#include <functional>
#include <spdlog/spdlog.h>
#include <windows.h>
#include <filesystem>
#include <flecs.h>
#include <vector>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <queue>
#include <stdexcept>
#include <unordered_map>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "Render/RenderGraph/Aliasing/RenderGraphAliasingSubsystem.h"
#include "Utilities/Utilities.h"
#include <BasicRenderer/Diagnostics/OutputTypes.h>
#include "BasicRenderer/Assets/Import/ModelLoader.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include <BasicRenderer/Pipeline/RendererSettings.h>
#include "PostProcessing/ToneMapping/TonemapTypes.h"
#include "PostProcessing/Upscaling/UpscalingManager.h"
#include "DebugUI/ScheduleInspector.h"
#include "DebugUI/MemoryIntrospectionWidget.h"
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include <BasicRenderer/Extensions/ResourceComponent.h>
#include "Render/MemoryIntrospectionAPI.h"
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodDiagnostics.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "VirtualGeometry/RayTracing/CLodRayTracingSystem.h"
#include "Diagnostics/Telemetry/FrameTaskGraphTelemetry.h"
#include "Scene/ECS/RendererECSManager.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

struct PreparedImGuiDrawData {
    ImDrawData drawData{};
    std::vector<std::unique_ptr<ImDrawList>> lists;
    rhi::Backend backend = rhi::Backend::Null;
    rhi::DescriptorHeapHandle resourceHeap{};

    PreparedImGuiDrawData(const ImDrawData& source, rhi::Backend selectedBackend,
        rhi::DescriptorHeapHandle heap);
    PreparedImGuiDrawData(const PreparedImGuiDrawData&) = delete;
    PreparedImGuiDrawData& operator=(const PreparedImGuiDrawData&) = delete;
};

class Menu {
public:
    static Menu& GetInstance();

    void Initialize(HWND hwnd, rhi::Swapchain swapChain);
    void Render(const RenderContext& context, rhi::CommandList commandList);
    std::shared_ptr<const PreparedImGuiDrawData> PrepareDrawData(const RenderContext& context);
    static void RecordPreparedDrawData(const PreparedImGuiDrawData& data,
        rhi::CommandList commandList, rhi::DescriptorSlot rtv,
        DirectX::XMUINT2 outputResolution);
    bool HandleInput(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
	void SetRenderGraph(org::RenderGraph* renderGraph) {
		m_renderGraph = renderGraph;
		clod::SetCLodDebugPanelGraphAvailable(renderGraph != nullptr);
	}
    // Every frame host epoch's graph, in execution order (M4 step 5): the schedule inspector shows the one picked. Statistics and
    // pass timings are the runtime's, shared by every graph, and the memory snapshot is the ECS world's.
    void SetEpochGraphs(std::vector<std::pair<uint32_t, org::RenderGraph*>> graphs) { m_epochGraphs = std::move(graphs); }
    // Drawn every frame between ImGui's NewFrame and Render, for tools that link the renderer.
    void SetExternalPanel(std::function<void()> panel, bool ownsMenuToggle = true)
    {
        m_externalPanel = std::move(panel);
        m_externalPanelOwnsMenuToggle = ownsMenuToggle;
    }
    void SetMenuEnabled(bool enabled) { m_menuEnabled = enabled; }
    void Cleanup();

    // ImGui descriptor heap allocator for user textures (slot 0 reserved for font atlas).
    uint32_t AllocateImGuiDescriptor();
    void FreeImGuiDescriptor(uint32_t index);
    ImTextureID GetImGuiGpuDescriptorHandle(uint32_t index);
    uint64_t GetImGuiCpuDescriptorHandle(uint32_t index) const {
        return rhi::dx12::get_descriptor_heap(g_pd3dSrvDescHeap.Get())->GetCPUDescriptorHandleForHeapStart().ptr +
            static_cast<uint64_t>(index) * imguiHeapIncrementSize_;
    }
    rhi::DescriptorHeapHandle GetImGuiHeapHandle() const {
		if (!g_pd3dSrvDescHeap) {
			return {};
		}
        return g_pd3dSrvDescHeap->GetHandle();
    }

private:
    static constexpr uint32_t kImGuiHeapCapacity = 64;
    rhi::DescriptorHeapPtr g_pd3dSrvDescHeap;
    uint64_t imguiHeapGpuStart_ = 0;
    uint32_t imguiHeapIncrementSize_ = 0;
    uint32_t imguiHeapNextSlot_ = 1; // slot 0 = font atlas
    std::queue<uint32_t> imguiHeapFreeSlots_;
#if BASICRENDERER_HAS_IMGUI_VULKAN
    std::unordered_map<uint32_t, VkDescriptorSet> imguiVkTextureIds_;
#endif
    std::mutex imguiHeapMutex_;
    rhi::Backend m_imguiBackend = rhi::Backend::Null;
    bool m_imguiWin32Initialized = false;
#if BASICRENDERER_HAS_IMGUI_VULKAN
    VkFormat m_imguiVkColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfoKHR m_imguiVkRenderingInfo{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR };
    VkDevice m_imguiVkDevice = VK_NULL_HANDLE;
    VkSampler m_imguiVkPreviewSampler = VK_NULL_HANDLE;
#endif

    Menu();

    struct SceneExplorerPendingEdit {
        bool hasPosition = false;
        DirectX::XMFLOAT3 position = { 0.0f, 0.0f, 0.0f };
        bool hasUniformScale = false;
        float uniformScale = 1.0f;
    };

    struct SceneExplorerNodeSnapshot {
        uint64_t stableId = 0;
        std::string name;
        bool hasPosition = false;
        DirectX::XMFLOAT3 position = { 0.0f, 0.0f, 0.0f };
        bool hasScale = false;
        float uniformScale = 1.0f;
        bool hasRotation = false;
        DirectX::XMFLOAT4 rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
        bool isRenderable = false;
        size_t meshCount = 0;
        bool skinned = false;
        std::vector<SceneExplorerNodeSnapshot> children;
    };

    uint64_t m_selectedSceneNodeStableId = 0;
    bool m_sceneExplorerSnapshotAvailable = false;
    bool m_sceneExplorerSnapshotTruncated = false;
    size_t m_sceneExplorerSnapshotNodeBudget = 0;
    SceneExplorerNodeSnapshot m_sceneExplorerRootSnapshot{};
    std::unordered_map<uint64_t, SceneExplorerPendingEdit> m_sceneExplorerPendingEdits;

	org::RenderGraph* m_renderGraph = nullptr;
    std::vector<std::pair<uint32_t, org::RenderGraph*>> m_epochGraphs;
    size_t m_inspectedEpochGraph = 0;

    uint64_t m_frameTaskGraphLastSequence = 0;
    br::telemetry::FrameTaskGraphSnapshot m_frameTaskGraphLatest{};
    bool m_frameTaskGraphHasData = false;
    std::vector<br::telemetry::FrameTaskGraphSnapshot> m_frameTaskGraphHistory;
    int m_frameTaskGraphAverageWindow = 30;
    bool m_frameTaskGraphPaused = false;
    br::render::SceneOverlapStatus m_sceneOverlapStatus{};

    int FindFileIndex(const std::vector<std::string>& hdrFiles, const std::string& existingFile);
    void DrawFrameTaskGraphWindow();
    void DrawAutoAliasPlannerWindow();

    void DrawEnvironmentsDropdown();
	void DrawOutputTypeDropdown();
    void DrawWindowResolutionCombo();
    void DrawUpscalingCombo();
    void DrawUpscalingQualityCombo();
    void DrawAmbientOcclusionSettings();
    void DrawTonemapTypeDropdown();
    void DrawBrowseButton(const std::wstring& targetDirectory);
    void DrawLoadModelButton();
    SceneExplorerNodeSnapshot BuildSceneExplorerSnapshot(flecs::entity node, size_t& remainingNodes, bool& truncated);
    const SceneExplorerNodeSnapshot* FindSceneExplorerSnapshotNode(const SceneExplorerNodeSnapshot& node, uint64_t stableId) const;
    SceneExplorerNodeSnapshot* FindSceneExplorerSnapshotNode(SceneExplorerNodeSnapshot& node, uint64_t stableId);
    void RefreshSceneExplorerSnapshot(size_t maxNodes);
    void OverlayPendingSceneExplorerEdits();
    void QueueSceneNodePositionChange(uint64_t stableId, const DirectX::XMFLOAT3& position);
    void QueueSceneNodeUniformScaleChange(uint64_t stableId, float uniformScale);
    void DisplaySceneNode(const SceneExplorerNodeSnapshot& node, bool isOnlyChild);
    void DisplaySceneGraph();
    void DisplaySelectedNode();
    void DrawPassTimingWindow();

    std::chrono::steady_clock::time_point m_startTime = std::chrono::steady_clock::now();

	bool m_meshShadersSupported = false;
    bool m_menuEnabled = true;
    std::function<void()> m_externalPanel;
    bool m_externalPanelOwnsMenuToggle = true;
    
    std::filesystem::path environmentsDir;

    std::string environmentName;
    std::vector<std::string> hdrFiles;

	std::function<std::string()> getEnvironmentName;
	std::function<void(std::string)> setEnvironment;

	bool imageBasedLightingEnabled = false;
    std::function<bool()> getImageBasedLightingEnabled;
    std::function<void(bool)> setImageBasedLightingEnabled;

	bool punctualLightingEnabled = false;
	std::function<bool()> getPunctualLightingEnabled;
	std::function<void(bool)> setPunctualLightingEnabled;

    bool shadowsEnabled = false;
	std::function<bool()> getShadowsEnabled;
	std::function<void(bool)> setShadowsEnabled;

	std::function<void(unsigned int)> setOutputType;
    std::function<void(unsigned int)> setTonemapType;
	std::function<unsigned int()> getTonemapType;

    bool indirectDrawsWereEnabled = false;


	bool occlusionCulling = true;
	std::function<bool()> getOcclusionCullingEnabled;
	std::function<void(bool)> setOcclusionCullingEnabled;

    float m_directionalShadowDistanceLowerBound = 0.0f;
    std::function<float()> getDirectionalShadowDistanceLowerBound;
    std::function<void(float)> setDirectionalShadowDistanceLowerBound;


    std::function<flecs::entity ()> getSceneRoot;
    std::function<void(uint64_t, DirectX::XMFLOAT3)> queueSceneNodePositionEdit;
    std::function<void(uint64_t, float)> queueSceneNodeUniformScaleEdit;

    bool allowTearing = false;
	std::function<bool()> getAllowTearing;
    std::function<void(bool)> setAllowTearing;

    bool drawBoundingSpheres = false;
	std::function<bool()> getDrawBoundingSpheres;
	std::function<void(bool)> setDrawBoundingSpheres;

    bool clusteredLighting = true;
	std::function<bool()> getClusteredLightingEnabled;
	std::function<void(bool)> setClusteredLightingEnabled;

    bool m_terrainRegionMaterialEvaluationEnabled = false;
    std::function<bool()> getTerrainRegionMaterialEvaluationEnabled;
    std::function<void(bool)> setTerrainRegionMaterialEvaluationEnabled;
    bool m_terrainRvtEnabled = false;
    std::function<bool()> getTerrainRvtEnabled;
    std::function<void(bool)> setTerrainRvtEnabled;
    bool m_forceDirectTerrainRvtFallback = false;
    std::function<bool()> getForceDirectTerrainRvtFallback;
    std::function<void(bool)> setForceDirectTerrainRvtFallback;
    bool m_terrainRvtRefreshStalePages = true;
    std::function<bool()> getTerrainRvtRefreshStalePages;
    std::function<void(bool)> setTerrainRvtRefreshStalePages;
    bool m_terrainRvtTelemetryDebug = false;
    std::function<bool()> getTerrainRvtTelemetryDebug;
    std::function<void(bool)> setTerrainRvtTelemetryDebug;
    int m_terrainRvtDebugView = 0;
    std::function<uint32_t()> getTerrainRvtDebugView;
    std::function<void(uint32_t)> setTerrainRvtDebugView;
    int m_terrainRvtPageSize = 128;
    std::function<uint32_t()> getTerrainRvtPageSize;
    std::function<void(uint32_t)> setTerrainRvtPageSize;
    int m_terrainRvtBorderTexels = 4;
    std::function<uint32_t()> getTerrainRvtBorderTexels;
    std::function<void(uint32_t)> setTerrainRvtBorderTexels;
    int m_terrainRvtMipCount = 14;
    std::function<uint32_t()> getTerrainRvtMipCount;
    std::function<void(uint32_t)> setTerrainRvtMipCount;
    float m_terrainRvtMipOffset = 0.0f;
    std::function<float()> getTerrainRvtMipOffset;
    std::function<void(float)> setTerrainRvtMipOffset;
    float m_terrainRvtSourceTexelsPerWorld = 24.0f;
    std::function<float()> getTerrainRvtSourceTexelsPerWorld;
    std::function<void(float)> setTerrainRvtSourceTexelsPerWorld;
    int m_terrainRvtPhysicalAtlasPagesWide = 32;
    std::function<uint32_t()> getTerrainRvtPhysicalAtlasPagesWide;
    std::function<void(uint32_t)> setTerrainRvtPhysicalAtlasPagesWide;
    int m_terrainRvtPhysicalAtlasPagesHigh = 32;
    std::function<uint32_t()> getTerrainRvtPhysicalAtlasPagesHigh;
    std::function<void(uint32_t)> setTerrainRvtPhysicalAtlasPagesHigh;
    int m_terrainRvtPhysicalAtlasPoolCount = 1;
    std::function<uint32_t()> getTerrainRvtPhysicalAtlasPoolCount;
    std::function<void(uint32_t)> setTerrainRvtPhysicalAtlasPoolCount;

    bool m_terrainStochasticSamplingEnabled = true;
    std::function<bool()> getTerrainStochasticSamplingEnabled;
    std::function<void(bool)> setTerrainStochasticSamplingEnabled;
    bool m_terrainStochasticDiffuseSamplingEnabled = true;
    std::function<bool()> getTerrainStochasticDiffuseSamplingEnabled;
    std::function<void(bool)> setTerrainStochasticDiffuseSamplingEnabled;
    bool m_terrainStochasticNormalSamplingEnabled = true;
    std::function<bool()> getTerrainStochasticNormalSamplingEnabled;
    std::function<void(bool)> setTerrainStochasticNormalSamplingEnabled;
    bool m_terrainStochasticDerivativeNormalSamplingEnabled = true;
    std::function<bool()> getTerrainStochasticDerivativeNormalSamplingEnabled;
    std::function<void(bool)> setTerrainStochasticDerivativeNormalSamplingEnabled;
    float m_terrainStochasticBlendCurve = 0.65f;
    std::function<float()> getTerrainStochasticBlendCurve;
    std::function<void(float)> setTerrainStochasticBlendCurve;
    bool m_terrainGaussianStochasticSamplingEnabled = false;
    std::function<bool()> getTerrainGaussianStochasticSamplingEnabled;
    std::function<void(bool)> setTerrainGaussianStochasticSamplingEnabled;
    bool m_parallaxOcclusionMappingEnabled = true;
    std::function<bool()> getParallaxOcclusionMappingEnabled;
    std::function<void(bool)> setParallaxOcclusionMappingEnabled;
    bool m_terrainParallaxOcclusionMappingEnabled = true;
    std::function<bool()> getTerrainParallaxOcclusionMappingEnabled;
    std::function<void(bool)> setTerrainParallaxOcclusionMappingEnabled;
    bool m_terrainReyesDisplacementEnabled = true;
    std::function<bool()> getTerrainReyesDisplacementEnabled;
    std::function<void(bool)> setTerrainReyesDisplacementEnabled;
    float m_terrainReyesDisplacementScale = 1.0f;
    std::function<float()> getTerrainReyesDisplacementScale;
    std::function<void(float)> setTerrainReyesDisplacementScale;
    float m_objectReyesDisplacementScale = 1.0f;
    std::function<float()> getObjectReyesDisplacementScale;
    std::function<void(float)> setObjectReyesDisplacementScale;
    float m_proceduralWindDisplacementScale = 1.0f;
    std::function<float()> getProceduralWindDisplacementScale;
    std::function<void(float)> setProceduralWindDisplacementScale;
    float m_proceduralWindGrassDisplacementScale = 1.0f;
    std::function<float()> getProceduralWindGrassDisplacementScale;
    std::function<void(float)> setProceduralWindGrassDisplacementScale;
    float m_proceduralWindGrassOscillationScale = 1.0f;
    std::function<float()> getProceduralWindGrassOscillationScale;
    std::function<void(float)> setProceduralWindGrassOscillationScale;
    float m_proceduralWindGrassFlutterFrequency = 1.0f;
    std::function<float()> getProceduralWindGrassFlutterFrequency;
    std::function<void(float)> setProceduralWindGrassFlutterFrequency;
    float m_proceduralWindEffectDistance = 10000.0f;
    std::function<void(float)> setProceduralWindEffectDistance;
    std::function<void(float)> setProceduralWindInnerRadius;
    float m_terrainParallaxHeightScale = 0.03f;
    std::function<float()> getTerrainParallaxHeightScale;
    std::function<void(float)> setTerrainParallaxHeightScale;
    float m_objectParallaxHeightScale = 1.0f;
    std::function<float()> getObjectParallaxHeightScale;
    std::function<void(float)> setObjectParallaxHeightScale;
    uint32_t m_terrainParallaxMaxSteps = 16u;
    std::function<uint32_t()> getTerrainParallaxMaxSteps;
    std::function<void(uint32_t)> setTerrainParallaxMaxSteps;
    float m_terrainParallaxFadeStartDistance = 2048.0f;
    std::function<float()> getTerrainParallaxFadeStartDistance;
    std::function<void(float)> setTerrainParallaxFadeStartDistance;
    float m_terrainParallaxFadeEndDistance = 8192.0f;
    std::function<float()> getTerrainParallaxFadeEndDistance;
    std::function<void(float)> setTerrainParallaxFadeEndDistance;

	bool m_gtaoEnabled = true;
	std::function<bool()> getGTAOEnabled;
	std::function<void(bool)> setGTAOEnabled;

	bool m_bloomEnabled = true;
	std::function<bool()> getBloomEnabled;
	std::function<void(bool)> setBloomEnabled;

	bool m_screenSpaceReflectionsEnabled = true;
	std::function<bool()> getScreenSpaceReflectionsEnabled;
	std::function<void(bool)> setScreenSpaceReflectionsEnabled;

    bool m_rayTracedReflectionsEnabled = false;
    bool m_pathTracingEnabled = false;
    std::function<bool()> getRayTracedReflectionsEnabled;
    std::function<void(bool)> setRayTracedReflectionsEnabled;
    bool m_rayTracedShadowsEnabled = false;
    std::function<void(bool)> setRayTracedShadowsEnabled;
    bool m_stochasticLightingEnabled = false;
    std::function<void(bool)> setStochasticLightingEnabled;
    bool m_stochasticLightingReference = false;
    std::function<void(bool)> setStochasticLightingReference;
    bool m_stochasticLightingAccumulate = false;
    std::function<void(bool)> setStochasticLightingAccumulate;
    std::function<uint32_t()> getStochasticLightingSamples;
    std::function<bool()> getStochasticLightingGuiding;
    std::function<bool()> getStochasticLightingDenoise;
    std::function<void(bool)> setStochasticLightingDenoise;
    std::function<void(bool)> setStochasticLightingGuiding;
    std::function<bool()> getStochasticLightingNormalize;
    std::function<void(bool)> setStochasticLightingNormalize;
    std::function<bool()> getStochasticLightingMixtureConfidence;
    std::function<void(bool)> setStochasticLightingMixtureConfidence;
    std::function<bool()> getStochasticLightingVisibilityGradient;
    std::function<void(bool)> setStochasticLightingVisibilityGradient;
    std::function<bool()> getStochasticLightingPaired;
    std::function<void(bool)> setStochasticLightingPaired;
    std::function<void(uint32_t)> setStochasticLightingSamples;
    std::function<uint32_t()> getStochasticLightingDownsample;
    std::function<void(uint32_t)> setStochasticLightingDownsample;
    uint32_t m_rayTracedPrimaryVisibilityMode = 0u;
    std::function<void(uint32_t)> setRayTracedPrimaryVisibilityMode;
    std::function<void(bool)> setPathTracingEnabled;
    // The path tracer's options, read every frame (PathTracePass).
    uint32_t m_pathTracingMaxBounces = 2u;
    uint32_t m_pathTracingReorderMode = 2u;
    uint32_t m_pathTracingOpacityMicromapTwoState = 1u;
    bool m_pathTracingAccumulate = false;
    bool m_pathTracingSunOnly = false;
    std::function<void(uint32_t)> setPathTracingMaxBounces;
    std::function<void(uint32_t)> setPathTracingReorderMode;
    std::function<void(uint32_t)> setPathTracingOpacityMicromapTwoState;
    std::function<void(bool)> setPathTracingAccumulate;
    std::function<void(bool)> setPathTracingSunOnly;
    // The physical lens (LensManager). The lens list is read from lenses/ when the menu is built.
    uint32_t m_lensMode = 0u;
    std::string m_lensFile;
    float m_lensFocusDistance = 3.0f;
    uint32_t m_lensFocusMode = 0u;
    DirectX::XMFLOAT2 m_lensAutofocusPoint{ 0.0f, 0.0f };
    float m_lensAutofocusRegion = 0.02f;
    float m_lensAutofocusSpeed = 8.0f;
    bool m_lensMonochromatic = true;
    float m_lensFNumber = 0.0f; // 0: wide open
    uint32_t m_lensFieldMode = 0u;
    uint32_t m_lensPolynomialDegree = 5u;
    std::vector<std::string> m_lensFiles;
    std::function<void(uint32_t)> setLensMode;
    std::function<void(std::string)> setLensFile;
    std::function<void(float)> setLensFocusDistance;
    std::function<void(uint32_t)> setLensFocusMode;
    std::function<void(DirectX::XMFLOAT2)> setLensAutofocusPoint;
    std::function<void(float)> setLensAutofocusRegion;
    std::function<void(float)> setLensAutofocusSpeed;
    std::function<void(bool)> setLensMonochromatic;
    std::function<void(float)> setLensFNumber;
    std::function<void(uint32_t)> setLensFieldMode;
    std::function<void(uint32_t)> setLensPolynomialDegree;
    // The lens's ghost flares (GhostFlareManager).
    bool m_lensFlareEnabled = true;
    uint32_t m_lensFlareMaxGhosts = 8u;
    uint32_t m_lensFlareGridResolution = 64u;
    uint32_t m_lensFlareWavelengths = 3u;
    uint32_t m_lensFlareMaxLights = 3u;
    float m_lensFlareIntensity = 1.0f;
    std::function<void(bool)> setLensFlareEnabled;
    std::function<void(uint32_t)> setLensFlareMaxGhosts;
    std::function<void(uint32_t)> setLensFlareGridResolution;
    std::function<void(uint32_t)> setLensFlareWavelengths;
    std::function<void(uint32_t)> setLensFlareMaxLights;
    std::function<void(float)> setLensFlareIntensity;

    bool m_jitterEnabled = true;
    std::function<bool()> getJitterEnabled;
    std::function<void(bool)> setJitterEnabled;

    bool m_rememberCameraPose = false;
    std::function<bool()> getRememberCameraPose;
    std::function<void(bool)> setRememberCameraPose;

    bool m_collectPassStatistics = true;
    std::function<bool()> getCollectPassStatistics;
    std::function<void(bool)> setCollectPassStatistics;
	bool m_collectPipelineStatistics = false;
	std::function<bool()> getCollectPipelineStatistics;
    std::function<void(bool)> setCollectPipelineStatistics;

	UpscalingMode m_currentUpscalingMode = UpscalingMode::None;
	std::function<UpscalingMode()> getUpscalingMode;
	std::function<void(UpscalingMode)> setUpscalingMode;
	bool m_dilatedMotionVectorsEnabled = true;
	std::function<bool()> getDilatedMotionVectorsEnabled;
	std::function<void(bool)> setDilatedMotionVectorsEnabled;

	UpscaleQualityMode m_currentUpscalingQualityMode = UpscaleQualityMode::Balanced;
	std::function<UpscaleQualityMode()> getUpscalingQualityMode;
    std::function<void(UpscaleQualityMode)> setUpscalingQualityMode;

    WindowResolutionPreset m_currentWindowResolutionPreset = WindowResolutionPreset::P1080;
    std::function<WindowResolutionPreset()> getWindowResolutionPreset;
    std::function<void(WindowResolutionPreset)> setWindowResolutionPreset;



    bool m_renderGraphBatchTraceEnabled = false;
    std::function<bool()> getRenderGraphBatchTraceEnabled;
    std::function<void(bool)> setRenderGraphBatchTraceEnabled;


    bool m_reshapeTexelAddressing = true;
    std::function<bool()> getReshapeTexelAddressing;
    std::function<void(bool)> setReshapeTexelAddressing;

    org::AutoAliasMode m_autoAliasMode = org::AutoAliasMode::Balanced;
    std::function<org::AutoAliasMode()> getAutoAliasMode;
    std::function<void(org::AutoAliasMode)> setAutoAliasMode;

    org::AutoAliasPackingStrategy m_autoAliasPackingStrategy = org::AutoAliasPackingStrategy::GreedySweepLine;
    std::function<org::AutoAliasPackingStrategy()> getAutoAliasPackingStrategy;
    std::function<void(org::AutoAliasPackingStrategy)> setAutoAliasPackingStrategy;


    uint32_t m_autoAliasPoolRetireIdleFrames = 120;
    std::function<uint32_t()> getAutoAliasPoolRetireIdleFrames;
    std::function<void(uint32_t)> setAutoAliasPoolRetireIdleFrames;

    float m_autoAliasPoolGrowthHeadroom = 1.5f;
    std::function<float()> getAutoAliasPoolGrowthHeadroom;
    std::function<void(float)> setAutoAliasPoolGrowthHeadroom;

	// Read at each use: the host installs its loader after the menu starts.
	std::function<std::function<void(const std::string&)>()> getLoadModel;
	std::function<std::function<void(const std::string&)>()> getLoadScript;
	std::vector<SettingsManager::Subscription> m_settingSubscriptions;
};

