#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "Integrations/Terrain/BrTerrain.h"
#include "BasicRenderer/Extensions/SettingAccess.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include <ORGClusterLOD/Runtime/CLodDiagnostics.h>
#include <ORGClusterLOD/Runtime/CLodTelemetry.h>
#include <ORGClusterLOD/Runtime/CLodOptions.h>

// BasicRenderer's debug panels over CLod (kCLod*PanelName below): CLod's settings, through the renderer's settings, and its
// telemetry, through the renderer's readback captures. One per process: the panels are registered with CLod's panel service as
// callbacks into it (EnsureCLodDebugPanelsRegistered), and pending readbacks hold it.
namespace br::render {

class CLodDebugPanel {
public:
    static CLodDebugPanel& Instance();

    // Draws the panel of that name inside the caller's container. The first draw binds the settings the panels show.
    void Draw(std::string_view name);
    bool CapturePending() const;
    void SetGraphAvailable(bool available) { m_graphAvailable = available; }
    // Drops the setting subscriptions and buffer lookups; the next draw binds them again.
    void Reset();

private:
    CLodDebugPanel() = default;

    void Initialize();
    void DrawTelemetry();
    void DrawCulling();
    void DrawRasterization();
    void DrawVirtualShadows();
    void DrawCLodLodHeightModeCombo();

    bool m_initialized = false;
    bool m_graphAvailable = false;
    std::vector<br::extensions::SettingSubscription> m_settingSubscriptions;

    struct CLodCaptureStats {
        uint32_t visibleClusterCount = 0;
        uint32_t uniqueViews = 0;
        uint32_t uniqueInstances = 0;
        uint32_t uniqueMeshlets = 0;
        uint32_t maxClustersPerView = 0;
        uint32_t maxClustersPerInstance = 0;
        float avgClustersPerView = 0.0f;
        float avgClustersPerInstance = 0.0f;
        float dominantViewPercent = 0.0f;
        float dominantInstancePercent = 0.0f;
    };

    struct CLodWorkGraphCaptureState {
        org::clod::CLodWorkGraphTelemetryCounters counters{};
        bool hasData = false;
        bool capturePending = false;
        uint64_t captureCount = 0;
        std::string status = "No captures yet.";

        bool captureStatsPending = false;
        uint64_t captureStatsId = 0;
        bool captureHasPendingCounter = false;
        bool captureHasPendingClusters = false;
        uint32_t capturePendingVisibleCount = 0;
        std::vector<org::clod::VisibleCluster> capturePendingClusters;
        bool captureStatsAvailable = false;
        CLodCaptureStats captureStats{};
    };

    CLodWorkGraphCaptureState m_clodTelemetry;
    CLodWorkGraphCaptureState m_shadowClodTelemetry;
    uint64_t m_directionalShadowDebugLastSequence = 0;
    org::clod::CLodDirectionalShadowDebugSnapshot m_directionalShadowDebugLatest{};

    struct CLodVirtualShadowCaptureState {
        org::vsm::VsmStats stats{};
        org::vsm::VsmFrameInfo frame{};
        bool hasData = false;
        bool capturePending = false;
        bool captureHasPendingStats = false;
        bool captureHasPendingFrame = false;
        uint64_t captureId = 0;
        uint64_t captureCount = 0;
        std::string status = "No VSM captures yet.";
    };

    CLodVirtualShadowCaptureState m_shadowVirtualShadowTelemetry;

    bool m_clodReyesTelemetryHasData = false;
    bool m_clodReyesTelemetryCapturePending = false;
    uint64_t m_clodReyesTelemetryCaptureId = 0;
    uint64_t m_clodReyesTelemetryCaptureCount = 0;
    bool m_clodReyesTelemetryHasPendingPhase1 = false;
    bool m_clodReyesTelemetryHasPendingPhase2 = false;
    org::clod::CLodReyesTelemetry m_clodReyesTelemetryPendingPhase1{};
    org::clod::CLodReyesTelemetry m_clodReyesTelemetryPendingPhase2{};
    org::clod::CLodReyesTelemetry m_clodReyesTelemetryPhase1{};
    org::clod::CLodReyesTelemetry m_clodReyesTelemetryPhase2{};
    std::string m_clodReyesTelemetryStatus = "No Reyes captures yet.";

    bool m_shadowClodReyesTelemetryHasData = false;
    bool m_shadowClodReyesTelemetryCapturePending = false;
    uint64_t m_shadowClodReyesTelemetryCaptureId = 0;
    uint64_t m_shadowClodReyesTelemetryCaptureCount = 0;
    org::clod::CLodReyesTelemetry m_shadowClodReyesTelemetryPhase1{};
    std::string m_shadowClodReyesTelemetryStatus = "No shadow Reyes captures yet.";

    struct CLodStreamingOpsHistorySample {
        std::chrono::steady_clock::time_point timestamp;
        org::clod::CLodStreamingOperationStats stats{};
    };

    uint64_t m_clodStreamingOpsLastSequence = 0;
    org::clod::CLodStreamingOperationStats m_clodStreamingOpsLatest{};
    std::vector<CLodStreamingOpsHistorySample> m_clodStreamingOpsHistory;

    bool m_clodAlphaTelemetryHasData = false;
    bool m_clodAlphaTelemetryCapturePending = false;
    uint64_t m_clodAlphaTelemetryCaptureId = 0;
    bool m_clodAlphaTelemetryHasPendingNodeCount = false;
    bool m_clodAlphaTelemetryHasPendingOverflow = false;
    bool m_clodAlphaTelemetryHasPendingStats = false;
    uint32_t m_clodAlphaTelemetryPendingNodeCount = 0;
    uint32_t m_clodAlphaTelemetryPendingOverflow = 0;
    uint32_t m_clodAlphaNodeCount = 0;
    uint32_t m_clodAlphaOverflowCount = 0;
    org::clod::CLodDeepVisibilityStats m_clodAlphaTelemetryPendingStats{};
    org::clod::CLodDeepVisibilityStats m_clodAlphaStats{};
    std::string m_clodAlphaTelemetryStatus = "No alpha captures yet.";

    org::clod::CLodDiagnosticBufferLookup m_telemetryQuery;
    org::clod::CLodDiagnosticBufferLookup m_shadowTelemetryQuery;
    org::clod::CLodDiagnosticBufferLookup m_reyesTelemetryPhase1Query;
    org::clod::CLodDiagnosticBufferLookup m_reyesTelemetryPhase2Query;
    org::clod::CLodDiagnosticBufferLookup m_shadowReyesTelemetryPhase1Query;
    org::clod::CLodDiagnosticBufferLookup m_visibleClustersQuery;
    org::clod::CLodDiagnosticBufferLookup m_visibleCounterQuery;
    org::clod::CLodDiagnosticBufferLookup m_shadowVisibleClustersQuery;
    org::clod::CLodDiagnosticBufferLookup m_shadowVisibleCounterQuery;
    org::clod::CLodDiagnosticBufferLookup m_shadowVirtualShadowStatsQuery;
    org::clod::CLodDiagnosticBufferLookup m_shadowVirtualShadowFrameQuery;
    org::clod::CLodDiagnosticBufferLookup m_alphaDeepVisibilityCounterQuery;
    org::clod::CLodDiagnosticBufferLookup m_alphaDeepVisibilityOverflowQuery;
    org::clod::CLodDiagnosticBufferLookup m_alphaDeepVisibilityStatsQuery;

    void TryFinalizeCLodCaptureStats(CLodWorkGraphCaptureState& captureState, uint64_t captureId, const char* captureLabel);
    void TryFinalizeCLodVirtualShadowCapture(uint64_t captureId);
    void TryFinalizeCLodReyesTelemetryCapture(uint64_t captureId);
    void TryFinalizeCLodAlphaTelemetryCapture(uint64_t captureId);

    bool m_clodFrustumCulling = true;
    std::function<bool()> getCLodFrustumCulling;
    std::function<void(bool)> setCLodFrustumCulling;

    org::clod::CLodCullingBackend m_clodCullingBackend = org::clod::CLodCullingBackend::WorkGraph;
    std::function<org::clod::CLodCullingBackend()> getCLodCullingBackend;
    std::function<void(org::clod::CLodCullingBackend)> setCLodCullingBackend;

    uint32_t m_clodPureComputePhase2ExpansionFactor = org::clod::CLodPureComputePhase2ExpansionFactorDefault;
    std::function<uint32_t()> getCLodPureComputePhase2ExpansionFactor;
    std::function<void(uint32_t)> setCLodPureComputePhase2ExpansionFactor;

    org::clod::CLodSoftwareRasterMode m_clodSoftwareRasterMode = org::clod::CLodSoftwareRasterMode::Disabled;
    std::function<org::clod::CLodSoftwareRasterMode()> getCLodSoftwareRasterMode;
    std::function<void(org::clod::CLodSoftwareRasterMode)> setCLodSoftwareRasterMode;

    org::clod::CLodVSMRasterMode m_clodVSMRasterMode = org::clod::CLodVSMRasterMode::Standard;
    std::function<org::clod::CLodVSMRasterMode()> getCLodVSMRasterMode;
    std::function<void(org::clod::CLodVSMRasterMode)> setCLodVSMRasterMode;

    org::clod::CLodTransparencyMode m_clodTransparencyMode = org::clod::CLodTransparencyMode::LinkedListDeepVisibility;
    std::function<org::clod::CLodTransparencyMode()> getCLodTransparencyMode;
    std::function<void(org::clod::CLodTransparencyMode)> setCLodTransparencyMode;

    bool m_clodDisableReyesRasterization = false;
    std::function<bool()> getCLodDisableReyesRasterization;
    std::function<void(bool)> setCLodDisableReyesRasterization;

    bool m_clodReyesGeometricNormal = true;
    std::function<bool()> getCLodReyesGeometricNormal;
    std::function<void(bool)> setCLodReyesGeometricNormal;

    float m_clodReyesObjectNormalMapBlend = org::clod::CLodReyesObjectNormalMapBlendDefault;
    std::function<float()> getCLodReyesObjectNormalMapBlend;
    std::function<void(float)> setCLodReyesObjectNormalMapBlend;

    float m_clodReyesTerrainNormalBlend = br::render::kTerrainReyesNormalBlendDefault;
    std::function<float()> getCLodReyesTerrainNormalBlend;
    std::function<void(float)> setCLodReyesTerrainNormalBlend;

    int m_clodReyesTerrainNormalMipBias = static_cast<int>(br::render::kTerrainReyesNormalMipBiasDefault);
    std::function<uint32_t()> getCLodReyesTerrainNormalMipBias;
    std::function<void(uint32_t)> setCLodReyesTerrainNormalMipBias;

    float m_clodReyesDiceRatePixels = org::clod::CLodReyesDiceRatePixelsDefault;
    std::function<float()> getCLodReyesDiceRatePixels;
    std::function<void(float)> setCLodReyesDiceRatePixels;

    bool m_clodReyesUseAabbOcclusion = false;
    std::function<bool()> getCLodReyesUseAabbOcclusion;
    std::function<void(bool)> setCLodReyesUseAabbOcclusion;

    bool m_clodDisableVirtualShadowPageCaching = false;
    std::function<bool()> getCLodDisableVirtualShadowPageCaching;
    std::function<void(bool)> setCLodDisableVirtualShadowPageCaching;

    uint32_t m_clodForceTraversalDepthRoot = org::clod::CLodForceTraversalDepthRootDisabled;
    std::function<uint32_t()> getCLodForceTraversalDepthRoot;
    std::function<void(uint32_t)> setCLodForceTraversalDepthRoot;

    uint32_t m_clodVisibleClusterCapacity = org::clod::CLodDefaultVisibleClusterCapacity;
    std::function<uint32_t()> getCLodVisibleClusterCapacity;
    std::function<void(uint32_t)> setCLodVisibleClusterCapacity;

    uint32_t m_clodDirectionalVirtualShadowMaxBackingResolution = org::vsm::VsmDefaultBackingResolution;
    std::function<uint32_t()> getCLodDirectionalVirtualShadowMaxBackingResolution;
    std::function<void(uint32_t)> setCLodDirectionalVirtualShadowMaxBackingResolution;

    uint32_t m_clodDirectionalVirtualShadowMaxPhysicalPages = org::vsm::VsmDefaultPhysicalPageCount;
    std::function<uint32_t()> getCLodDirectionalVirtualShadowMaxPhysicalPages;
    std::function<void(uint32_t)> setCLodDirectionalVirtualShadowMaxPhysicalPages;

    float m_clodDirectionalVirtualShadowLodBias = org::vsm::VsmDefaultDirectionalLodBias;
    std::function<float()> getCLodDirectionalVirtualShadowLodBias;
    std::function<void(float)> setCLodDirectionalVirtualShadowLodBias;

    float m_clodLocalVirtualShadowLodBias = org::vsm::VsmDefaultLocalLodBias;
    std::function<float()> getCLodLocalVirtualShadowLodBias;
    std::function<void(float)> setCLodLocalVirtualShadowLodBias;

    float m_clodLocalVirtualShadowMovingLodBias = org::vsm::VsmDefaultLocalMovingLodBias;
    std::function<float()> getCLodLocalVirtualShadowMovingLodBias;
    std::function<void(float)> setCLodLocalVirtualShadowMovingLodBias;

    bool m_clodDirectionalVirtualShadowAutoLodBias = true;
    std::function<bool()> getCLodDirectionalVirtualShadowAutoLodBias;
    std::function<void(bool)> setCLodDirectionalVirtualShadowAutoLodBias;

    float m_clodDirectionalVirtualShadowAutoLodBiasScale = 1.0f;
    std::function<float()> getCLodDirectionalVirtualShadowAutoLodBiasScale;
    std::function<void(float)> setCLodDirectionalVirtualShadowAutoLodBiasScale;

    bool m_clodDirectionalVirtualShadowPredictiveLodInvalidation = false;
    std::function<bool()> getCLodDirectionalVirtualShadowPredictiveLodInvalidation;
    std::function<void(bool)> setCLodDirectionalVirtualShadowPredictiveLodInvalidation;

    float m_clodDirectionalVirtualShadowSourceAngleDegrees = org::vsm::VsmDefaultDirectionalSourceAngleDegrees;
    std::function<float()> getCLodDirectionalVirtualShadowSourceAngleDegrees;
    std::function<void(float)> setCLodDirectionalVirtualShadowSourceAngleDegrees;

    uint32_t m_clodDirectionalVirtualShadowSmrtRayCountDirectional = org::vsm::VsmDefaultSmrtRayCountDirectional;
    std::function<uint32_t()> getCLodDirectionalVirtualShadowSmrtRayCountDirectional;
    std::function<void(uint32_t)> setCLodDirectionalVirtualShadowSmrtRayCountDirectional;

    uint32_t m_clodDirectionalVirtualShadowSmrtSamplesPerRayDirectional = org::vsm::VsmDefaultSmrtSamplesPerRayDirectional;
    std::function<uint32_t()> getCLodDirectionalVirtualShadowSmrtSamplesPerRayDirectional;
    std::function<void(uint32_t)> setCLodDirectionalVirtualShadowSmrtSamplesPerRayDirectional;

    float m_clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees = org::vsm::VsmDefaultSmrtMaxRayAngleFromLightDegrees;
    std::function<float()> getCLodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees;
    std::function<void(float)> setCLodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees;

    float m_clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional = org::vsm::VsmDefaultSmrtRayLengthScaleDirectional;
    std::function<float()> getCLodDirectionalVirtualShadowSmrtRayLengthScaleDirectional;
    std::function<void(float)> setCLodDirectionalVirtualShadowSmrtRayLengthScaleDirectional;

    float m_clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld = org::vsm::VsmDefaultSmrtMaxTraceDistanceWorld;
    std::function<float()> getCLodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld;
    std::function<void(float)> setCLodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld;

    float m_clodDirectionalVirtualShadowSmrtMaxLateralTexels = org::vsm::VsmDefaultSmrtMaxLateralTexels;
    std::function<float()> getCLodDirectionalVirtualShadowSmrtMaxLateralTexels;
    std::function<void(float)> setCLodDirectionalVirtualShadowSmrtMaxLateralTexels;

    bool m_clodDirectionalVirtualShadowReceiverTraceEnabled = org::vsm::VsmDefaultReceiverTraceEnabled;
    std::function<bool()> getCLodDirectionalVirtualShadowReceiverTraceEnabled;
    std::function<void(bool)> setCLodDirectionalVirtualShadowReceiverTraceEnabled;

    uint32_t m_clodDirectionalVirtualShadowReceiverTraceSampleCount = org::vsm::VsmDefaultReceiverTraceSampleCount;
    std::function<uint32_t()> getCLodDirectionalVirtualShadowReceiverTraceSampleCount;
    std::function<void(uint32_t)> setCLodDirectionalVirtualShadowReceiverTraceSampleCount;

    float m_clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld = org::vsm::VsmDefaultReceiverTraceMaxDistanceWorld;
    std::function<float()> getCLodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld;
    std::function<void(float)> setCLodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld;

    float m_clodDirectionalVirtualShadowReceiverTraceUncertaintyScale = org::vsm::VsmDefaultReceiverTraceUncertaintyScale;
    std::function<float()> getCLodDirectionalVirtualShadowReceiverTraceUncertaintyScale;
    std::function<void(float)> setCLodDirectionalVirtualShadowReceiverTraceUncertaintyScale;

    float m_clodDirectionalVirtualShadowReceiverTraceDepthSafetyScale = org::vsm::VsmDefaultReceiverTraceDepthSafetyScale;
    std::function<float()> getCLodDirectionalVirtualShadowReceiverTraceDepthSafetyScale;
    std::function<void(float)> setCLodDirectionalVirtualShadowReceiverTraceDepthSafetyScale;

    uint8_t m_numDirectionalLightCascades = 0u;
    std::function<uint8_t()> getNumDirectionalLightCascades;
    std::function<void(uint8_t)> setNumDirectionalLightCascades;

    org::clod::CLodLodHeightMode m_currentCLodLodHeightMode = org::clod::CLodLodHeightMode::OutputHeight;
    std::function<org::clod::CLodLodHeightMode()> getCLodLodHeightMode;
    std::function<void(org::clod::CLodLodHeightMode)> setCLodLodHeightMode;

    uint32_t m_clodStreamingCpuUploadBudgetRequests = 64;
    std::function<uint32_t()> getCLodStreamingCpuUploadBudgetRequests;
    std::function<void(uint32_t)> setCLodStreamingCpuUploadBudgetRequests;

    bool m_clodStreamingEnableDirectStorage = true;
    std::function<bool()> getCLodStreamingEnableDirectStorage;
    std::function<void(bool)> setCLodStreamingEnableDirectStorage;
};

// The panels, registered with the debug panel service CLod uses (CLodDebugPanelService: the module host's, or CLod's own
// without one). A host opens a container titled with the panel's name and calls its draw inside, on its UI thread between
// ImGui's NewFrame and Render. BasicRenderer's menu draws each where it always sat:
inline constexpr std::string_view kCLodTelemetryPanelName = "CLod Work Graph Telemetry";        // its own window
inline constexpr std::string_view kCLodCullingPanelName = "CLod Culling and Streaming";         // inside "Geometry and Culling"
inline constexpr std::string_view kCLodRasterizationPanelName = "CLod Rasterization and Reyes"; // a collapsing section
inline constexpr std::string_view kCLodVirtualShadowsPanelName = "Virtual Shadows";             // a collapsing section

// Whether a module panel is one of these: the menu's list of module panels leaves them out.
inline bool IsCLodDebugPanelName(std::string_view name) {
    return name == kCLodTelemetryPanelName || name == kCLodCullingPanelName || name == kCLodRasterizationPanelName
        || name == kCLodVirtualShadowsPanelName;
}

// Registers the panels with the service CLod uses now, unless they already are (again after the host changed). Any thread.
// The panels' state is process-wide: it outlives graphs, extensions and registrations.
void EnsureCLodDebugPanelsRegistered();
// Draws the panel of that name inside the caller's open container, through the panel service (CLodDrawDebugPanels). False
// when it drew nothing: no such panel, or a host that draws its panels itself. UI thread.
bool DrawCLodDebugPanel(std::string_view name);
// Whether the telemetry panel waits for a work graph telemetry capture (which needs CLod's telemetry requested).
bool IsCLodDebugCapturePending();
// Whether a render graph exists: the telemetry panel offers captures only then. The menu reports it as it sets its graph.
void SetCLodDebugPanelGraphAvailable(bool available);
// Drops the panels' setting subscriptions and buffer lookups (before the renderer that holds CLod's directory goes). A later
// draw starts them again.
void ResetCLodDebugPanels();

} // namespace br::render
