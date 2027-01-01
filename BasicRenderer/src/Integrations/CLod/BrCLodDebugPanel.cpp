#include "Integrations/CLod/BrCLodDebugPanel.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <mutex>
#include <numeric>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <imgui.h>
#include <implot.h>
#include <spdlog/spdlog.h>

#include <ORGModuleServices/Modules/DebugPanelService.h>
#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGVirtualShadowMaps/VsmLightDirection.h>

#include "BasicRenderer/Diagnostics/ReadbackCaptures.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "Runtime/Settings/SettingsManager.h"

// CLod's debug panels: the work graph telemetry window and CLod's settings sections, as the renderer's menu drew them before
// they moved here. Their state lives as long as the process (readback callbacks hold the panel), as the menu's did.
namespace br::render {

CLodDebugPanel& CLodDebugPanel::Instance() {
    static CLodDebugPanel panel;
    return panel;
}

void CLodDebugPanel::Initialize() {
    if (m_initialized) {
        return;
    }
    m_initialized = true;

    // Helper to set an observer on a setting which updates local copies of settings
    auto observerSetting = [&](auto& localCopy, const std::string& settingName) {
        m_settingSubscriptions.push_back(SettingsManager::GetInstance().addObserver<std::decay_t<decltype(localCopy)>>(settingName,
            [&localCopy](const std::decay_t<decltype(localCopy)>& newValue) {
                localCopy = newValue;
            }));
    };
    auto& settingsManager = SettingsManager::GetInstance();

    getCLodFrustumCulling = settingsManager.getSettingGetter<bool>(org::clod::CLodFrustumCullingSettingName);
    setCLodFrustumCulling = settingsManager.getSettingSetter<bool>(org::clod::CLodFrustumCullingSettingName);
    m_clodFrustumCulling = getCLodFrustumCulling();
    observerSetting(m_clodFrustumCulling, org::clod::CLodFrustumCullingSettingName);

    getCLodCullingBackend = settingsManager.getSettingGetter<org::clod::CLodCullingBackend>(org::clod::CLodCullingBackendSettingName);
    setCLodCullingBackend = settingsManager.getSettingSetter<org::clod::CLodCullingBackend>(org::clod::CLodCullingBackendSettingName);
    m_clodCullingBackend = getCLodCullingBackend();
    observerSetting(m_clodCullingBackend, org::clod::CLodCullingBackendSettingName);

    getCLodPureComputePhase2ExpansionFactor =
        settingsManager.getSettingGetter<uint32_t>(org::clod::CLodPureComputePhase2ExpansionFactorSettingName);
    setCLodPureComputePhase2ExpansionFactor =
        settingsManager.getSettingSetter<uint32_t>(org::clod::CLodPureComputePhase2ExpansionFactorSettingName);
    m_clodPureComputePhase2ExpansionFactor =
        org::clod::CLodNormalizePureComputePhase2ExpansionFactor(getCLodPureComputePhase2ExpansionFactor());
    observerSetting(m_clodPureComputePhase2ExpansionFactor, org::clod::CLodPureComputePhase2ExpansionFactorSettingName);

    getCLodSoftwareRasterMode = settingsManager.getSettingGetter<org::clod::CLodSoftwareRasterMode>(org::clod::CLodSoftwareRasterModeSettingName);
    setCLodSoftwareRasterMode = settingsManager.getSettingSetter<org::clod::CLodSoftwareRasterMode>(org::clod::CLodSoftwareRasterModeSettingName);
    m_clodSoftwareRasterMode = getCLodSoftwareRasterMode();
    observerSetting(m_clodSoftwareRasterMode, org::clod::CLodSoftwareRasterModeSettingName);

    getCLodVSMRasterMode = settingsManager.getSettingGetter<org::clod::CLodVSMRasterMode>(org::clod::CLodVSMRasterModeSettingName);
    setCLodVSMRasterMode = settingsManager.getSettingSetter<org::clod::CLodVSMRasterMode>(org::clod::CLodVSMRasterModeSettingName);
    m_clodVSMRasterMode = getCLodVSMRasterMode();
    observerSetting(m_clodVSMRasterMode, org::clod::CLodVSMRasterModeSettingName);

    getCLodTransparencyMode = settingsManager.getSettingGetter<org::clod::CLodTransparencyMode>(org::clod::CLodTransparencyModeSettingName);
    setCLodTransparencyMode = settingsManager.getSettingSetter<org::clod::CLodTransparencyMode>(org::clod::CLodTransparencyModeSettingName);
    m_clodTransparencyMode = getCLodTransparencyMode();
    observerSetting(m_clodTransparencyMode, org::clod::CLodTransparencyModeSettingName);

    getCLodDisableReyesRasterization = settingsManager.getSettingGetter<bool>(org::clod::CLodDisableReyesRasterizationSettingName);
    setCLodDisableReyesRasterization = settingsManager.getSettingSetter<bool>(org::clod::CLodDisableReyesRasterizationSettingName);
    m_clodDisableReyesRasterization = getCLodDisableReyesRasterization();
    observerSetting(m_clodDisableReyesRasterization, org::clod::CLodDisableReyesRasterizationSettingName);

    getCLodReyesGeometricNormal = settingsManager.getSettingGetter<bool>(org::clod::CLodReyesGeometricNormalSettingName);
    setCLodReyesGeometricNormal = settingsManager.getSettingSetter<bool>(org::clod::CLodReyesGeometricNormalSettingName);
    m_clodReyesGeometricNormal = getCLodReyesGeometricNormal();
    observerSetting(m_clodReyesGeometricNormal, org::clod::CLodReyesGeometricNormalSettingName);

    getCLodReyesObjectNormalMapBlend = settingsManager.getSettingGetter<float>(org::clod::CLodReyesObjectNormalMapBlendSettingName);
    setCLodReyesObjectNormalMapBlend = settingsManager.getSettingSetter<float>(org::clod::CLodReyesObjectNormalMapBlendSettingName);
    m_clodReyesObjectNormalMapBlend = getCLodReyesObjectNormalMapBlend();
    observerSetting(m_clodReyesObjectNormalMapBlend, org::clod::CLodReyesObjectNormalMapBlendSettingName);

    getCLodReyesTerrainNormalBlend = settingsManager.getSettingGetter<float>(br::render::kTerrainReyesNormalBlendSettingName);
    setCLodReyesTerrainNormalBlend = settingsManager.getSettingSetter<float>(br::render::kTerrainReyesNormalBlendSettingName);
    m_clodReyesTerrainNormalBlend = getCLodReyesTerrainNormalBlend();
    observerSetting(m_clodReyesTerrainNormalBlend, br::render::kTerrainReyesNormalBlendSettingName);

    getCLodReyesTerrainNormalMipBias = settingsManager.getSettingGetter<uint32_t>(br::render::kTerrainReyesNormalMipBiasSettingName);
    setCLodReyesTerrainNormalMipBias = settingsManager.getSettingSetter<uint32_t>(br::render::kTerrainReyesNormalMipBiasSettingName);
    m_clodReyesTerrainNormalMipBias = static_cast<int>(getCLodReyesTerrainNormalMipBias());
    m_settingSubscriptions.push_back(settingsManager.addObserver<uint32_t>(
        br::render::kTerrainReyesNormalMipBiasSettingName,
        [this](const uint32_t& newValue) {
            m_clodReyesTerrainNormalMipBias = static_cast<int>(newValue);
        }));

    getCLodReyesDiceRatePixels = settingsManager.getSettingGetter<float>(org::clod::CLodReyesDiceRatePixelsSettingName);
    setCLodReyesDiceRatePixels = settingsManager.getSettingSetter<float>(org::clod::CLodReyesDiceRatePixelsSettingName);
    m_clodReyesDiceRatePixels = getCLodReyesDiceRatePixels();
    observerSetting(m_clodReyesDiceRatePixels, org::clod::CLodReyesDiceRatePixelsSettingName);

    getCLodReyesUseAabbOcclusion = settingsManager.getSettingGetter<bool>(org::clod::CLodReyesUseAabbOcclusionSettingName);
    setCLodReyesUseAabbOcclusion = settingsManager.getSettingSetter<bool>(org::clod::CLodReyesUseAabbOcclusionSettingName);
    m_clodReyesUseAabbOcclusion = getCLodReyesUseAabbOcclusion();
    observerSetting(m_clodReyesUseAabbOcclusion, org::clod::CLodReyesUseAabbOcclusionSettingName);

    getCLodDisableVirtualShadowPageCaching = settingsManager.getSettingGetter<bool>(org::vsm::VsmDisableVirtualShadowPageCachingSettingName);
    setCLodDisableVirtualShadowPageCaching = settingsManager.getSettingSetter<bool>(org::vsm::VsmDisableVirtualShadowPageCachingSettingName);
    m_clodDisableVirtualShadowPageCaching = getCLodDisableVirtualShadowPageCaching();
    observerSetting(m_clodDisableVirtualShadowPageCaching, org::vsm::VsmDisableVirtualShadowPageCachingSettingName);

    getCLodForceTraversalDepthRoot = settingsManager.getSettingGetter<uint32_t>(org::clod::CLodForceTraversalDepthRootSettingName);
    setCLodForceTraversalDepthRoot = settingsManager.getSettingSetter<uint32_t>(org::clod::CLodForceTraversalDepthRootSettingName);
    m_clodForceTraversalDepthRoot = getCLodForceTraversalDepthRoot();
    observerSetting(m_clodForceTraversalDepthRoot, org::clod::CLodForceTraversalDepthRootSettingName);

    getCLodVisibleClusterCapacity = settingsManager.getSettingGetter<uint32_t>(org::clod::CLodVisibleClusterCapacitySettingName);
    setCLodVisibleClusterCapacity = settingsManager.getSettingSetter<uint32_t>(org::clod::CLodVisibleClusterCapacitySettingName);
    m_clodVisibleClusterCapacity = getCLodVisibleClusterCapacity();
    observerSetting(m_clodVisibleClusterCapacity, org::clod::CLodVisibleClusterCapacitySettingName);

    getCLodDirectionalVirtualShadowMaxBackingResolution = settingsManager.getSettingGetter<uint32_t>(org::vsm::VsmDirectionalMaxBackingResolutionSettingName);
    setCLodDirectionalVirtualShadowMaxBackingResolution = settingsManager.getSettingSetter<uint32_t>(org::vsm::VsmDirectionalMaxBackingResolutionSettingName);
    m_clodDirectionalVirtualShadowMaxBackingResolution = getCLodDirectionalVirtualShadowMaxBackingResolution();
    observerSetting(m_clodDirectionalVirtualShadowMaxBackingResolution, org::vsm::VsmDirectionalMaxBackingResolutionSettingName);

    getCLodDirectionalVirtualShadowMaxPhysicalPages = settingsManager.getSettingGetter<uint32_t>(org::vsm::VsmDirectionalMaxPhysicalPagesSettingName);
    setCLodDirectionalVirtualShadowMaxPhysicalPages = settingsManager.getSettingSetter<uint32_t>(org::vsm::VsmDirectionalMaxPhysicalPagesSettingName);
    m_clodDirectionalVirtualShadowMaxPhysicalPages = getCLodDirectionalVirtualShadowMaxPhysicalPages();
    observerSetting(m_clodDirectionalVirtualShadowMaxPhysicalPages, org::vsm::VsmDirectionalMaxPhysicalPagesSettingName);

    getCLodDirectionalVirtualShadowLodBias = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalLodBiasSettingName);
    setCLodDirectionalVirtualShadowLodBias = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalLodBiasSettingName);
    m_clodDirectionalVirtualShadowLodBias = getCLodDirectionalVirtualShadowLodBias();
    observerSetting(m_clodDirectionalVirtualShadowLodBias, org::vsm::VsmDirectionalLodBiasSettingName);

    getCLodLocalVirtualShadowLodBias = settingsManager.getSettingGetter<float>(org::vsm::VsmLocalLodBiasSettingName);
    setCLodLocalVirtualShadowLodBias = settingsManager.getSettingSetter<float>(org::vsm::VsmLocalLodBiasSettingName);
    m_clodLocalVirtualShadowLodBias = getCLodLocalVirtualShadowLodBias();
    observerSetting(m_clodLocalVirtualShadowLodBias, org::vsm::VsmLocalLodBiasSettingName);

    getCLodLocalVirtualShadowMovingLodBias = settingsManager.getSettingGetter<float>(org::vsm::VsmLocalMovingLodBiasSettingName);
    setCLodLocalVirtualShadowMovingLodBias = settingsManager.getSettingSetter<float>(org::vsm::VsmLocalMovingLodBiasSettingName);
    m_clodLocalVirtualShadowMovingLodBias = getCLodLocalVirtualShadowMovingLodBias();
    observerSetting(m_clodLocalVirtualShadowMovingLodBias, org::vsm::VsmLocalMovingLodBiasSettingName);

    getCLodDirectionalVirtualShadowAutoLodBias = settingsManager.getSettingGetter<bool>(org::vsm::VsmDirectionalAutoLodBiasSettingName);
    setCLodDirectionalVirtualShadowAutoLodBias = settingsManager.getSettingSetter<bool>(org::vsm::VsmDirectionalAutoLodBiasSettingName);
    m_clodDirectionalVirtualShadowAutoLodBias = getCLodDirectionalVirtualShadowAutoLodBias();
    observerSetting(m_clodDirectionalVirtualShadowAutoLodBias, org::vsm::VsmDirectionalAutoLodBiasSettingName);

    getCLodDirectionalVirtualShadowAutoLodBiasScale = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalAutoLodBiasScaleSettingName);
    setCLodDirectionalVirtualShadowAutoLodBiasScale = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalAutoLodBiasScaleSettingName);
    m_clodDirectionalVirtualShadowAutoLodBiasScale = getCLodDirectionalVirtualShadowAutoLodBiasScale();
    observerSetting(m_clodDirectionalVirtualShadowAutoLodBiasScale, org::vsm::VsmDirectionalAutoLodBiasScaleSettingName);

    getCLodDirectionalVirtualShadowPredictiveLodInvalidation = settingsManager.getSettingGetter<bool>(org::vsm::VsmDirectionalPredictiveLodInvalidationSettingName);
    setCLodDirectionalVirtualShadowPredictiveLodInvalidation = settingsManager.getSettingSetter<bool>(org::vsm::VsmDirectionalPredictiveLodInvalidationSettingName);
    m_clodDirectionalVirtualShadowPredictiveLodInvalidation = getCLodDirectionalVirtualShadowPredictiveLodInvalidation();
    observerSetting(m_clodDirectionalVirtualShadowPredictiveLodInvalidation, org::vsm::VsmDirectionalPredictiveLodInvalidationSettingName);

    getCLodDirectionalVirtualShadowSourceAngleDegrees = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalSourceAngleDegreesSettingName);
    setCLodDirectionalVirtualShadowSourceAngleDegrees = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalSourceAngleDegreesSettingName);
    m_clodDirectionalVirtualShadowSourceAngleDegrees = getCLodDirectionalVirtualShadowSourceAngleDegrees();
    observerSetting(m_clodDirectionalVirtualShadowSourceAngleDegrees, org::vsm::VsmDirectionalSourceAngleDegreesSettingName);

    getCLodDirectionalVirtualShadowSmrtRayCountDirectional = settingsManager.getSettingGetter<uint32_t>(org::vsm::VsmDirectionalSmrtRayCountDirectionalSettingName);
    setCLodDirectionalVirtualShadowSmrtRayCountDirectional = settingsManager.getSettingSetter<uint32_t>(org::vsm::VsmDirectionalSmrtRayCountDirectionalSettingName);
    m_clodDirectionalVirtualShadowSmrtRayCountDirectional = getCLodDirectionalVirtualShadowSmrtRayCountDirectional();
    observerSetting(m_clodDirectionalVirtualShadowSmrtRayCountDirectional, org::vsm::VsmDirectionalSmrtRayCountDirectionalSettingName);

    getCLodDirectionalVirtualShadowSmrtSamplesPerRayDirectional = settingsManager.getSettingGetter<uint32_t>(org::vsm::VsmDirectionalSmrtSamplesPerRayDirectionalSettingName);
    setCLodDirectionalVirtualShadowSmrtSamplesPerRayDirectional = settingsManager.getSettingSetter<uint32_t>(org::vsm::VsmDirectionalSmrtSamplesPerRayDirectionalSettingName);
    m_clodDirectionalVirtualShadowSmrtSamplesPerRayDirectional = getCLodDirectionalVirtualShadowSmrtSamplesPerRayDirectional();
    observerSetting(m_clodDirectionalVirtualShadowSmrtSamplesPerRayDirectional, org::vsm::VsmDirectionalSmrtSamplesPerRayDirectionalSettingName);

    getCLodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalSmrtMaxRayAngleFromLightDegreesSettingName);
    setCLodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalSmrtMaxRayAngleFromLightDegreesSettingName);
    m_clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees = getCLodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees();
    observerSetting(m_clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees, org::vsm::VsmDirectionalSmrtMaxRayAngleFromLightDegreesSettingName);

    getCLodDirectionalVirtualShadowSmrtRayLengthScaleDirectional = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalSmrtRayLengthScaleDirectionalSettingName);
    setCLodDirectionalVirtualShadowSmrtRayLengthScaleDirectional = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalSmrtRayLengthScaleDirectionalSettingName);
    m_clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional = getCLodDirectionalVirtualShadowSmrtRayLengthScaleDirectional();
    observerSetting(m_clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional, org::vsm::VsmDirectionalSmrtRayLengthScaleDirectionalSettingName);

    getCLodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalSmrtMaxTraceDistanceWorldSettingName);
    setCLodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalSmrtMaxTraceDistanceWorldSettingName);
    m_clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld = getCLodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld();
    observerSetting(m_clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld, org::vsm::VsmDirectionalSmrtMaxTraceDistanceWorldSettingName);

    getCLodDirectionalVirtualShadowSmrtMaxLateralTexels = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalSmrtMaxLateralTexelsSettingName);
    setCLodDirectionalVirtualShadowSmrtMaxLateralTexels = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalSmrtMaxLateralTexelsSettingName);
    m_clodDirectionalVirtualShadowSmrtMaxLateralTexels = getCLodDirectionalVirtualShadowSmrtMaxLateralTexels();
    observerSetting(m_clodDirectionalVirtualShadowSmrtMaxLateralTexels, org::vsm::VsmDirectionalSmrtMaxLateralTexelsSettingName);

    getCLodDirectionalVirtualShadowReceiverTraceEnabled = settingsManager.getSettingGetter<bool>(org::vsm::VsmDirectionalReceiverTraceEnabledSettingName);
    setCLodDirectionalVirtualShadowReceiverTraceEnabled = settingsManager.getSettingSetter<bool>(org::vsm::VsmDirectionalReceiverTraceEnabledSettingName);
    m_clodDirectionalVirtualShadowReceiverTraceEnabled = getCLodDirectionalVirtualShadowReceiverTraceEnabled();
    observerSetting(m_clodDirectionalVirtualShadowReceiverTraceEnabled, org::vsm::VsmDirectionalReceiverTraceEnabledSettingName);

    getCLodDirectionalVirtualShadowReceiverTraceSampleCount = settingsManager.getSettingGetter<uint32_t>(org::vsm::VsmDirectionalReceiverTraceSampleCountSettingName);
    setCLodDirectionalVirtualShadowReceiverTraceSampleCount = settingsManager.getSettingSetter<uint32_t>(org::vsm::VsmDirectionalReceiverTraceSampleCountSettingName);
    m_clodDirectionalVirtualShadowReceiverTraceSampleCount = getCLodDirectionalVirtualShadowReceiverTraceSampleCount();
    observerSetting(m_clodDirectionalVirtualShadowReceiverTraceSampleCount, org::vsm::VsmDirectionalReceiverTraceSampleCountSettingName);

    getCLodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalReceiverTraceMaxDistanceWorldSettingName);
    setCLodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalReceiverTraceMaxDistanceWorldSettingName);
    m_clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld = getCLodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld();
    observerSetting(m_clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld, org::vsm::VsmDirectionalReceiverTraceMaxDistanceWorldSettingName);

    getCLodDirectionalVirtualShadowReceiverTraceUncertaintyScale = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalReceiverTraceUncertaintyScaleSettingName);
    setCLodDirectionalVirtualShadowReceiverTraceUncertaintyScale = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalReceiverTraceUncertaintyScaleSettingName);
    m_clodDirectionalVirtualShadowReceiverTraceUncertaintyScale = getCLodDirectionalVirtualShadowReceiverTraceUncertaintyScale();
    observerSetting(m_clodDirectionalVirtualShadowReceiverTraceUncertaintyScale, org::vsm::VsmDirectionalReceiverTraceUncertaintyScaleSettingName);

    getCLodDirectionalVirtualShadowReceiverTraceDepthSafetyScale = settingsManager.getSettingGetter<float>(org::vsm::VsmDirectionalReceiverTraceDepthSafetyScaleSettingName);
    setCLodDirectionalVirtualShadowReceiverTraceDepthSafetyScale = settingsManager.getSettingSetter<float>(org::vsm::VsmDirectionalReceiverTraceDepthSafetyScaleSettingName);
    m_clodDirectionalVirtualShadowReceiverTraceDepthSafetyScale = getCLodDirectionalVirtualShadowReceiverTraceDepthSafetyScale();
    observerSetting(m_clodDirectionalVirtualShadowReceiverTraceDepthSafetyScale, org::vsm::VsmDirectionalReceiverTraceDepthSafetyScaleSettingName);

    getNumDirectionalLightCascades = settingsManager.getSettingGetter<uint8_t>("numDirectionalLightCascades");
    setNumDirectionalLightCascades = settingsManager.getSettingSetter<uint8_t>("numDirectionalLightCascades");
    m_numDirectionalLightCascades = getNumDirectionalLightCascades();
    observerSetting(m_numDirectionalLightCascades, "numDirectionalLightCascades");

    getCLodLodHeightMode = settingsManager.getSettingGetter<org::clod::CLodLodHeightMode>(org::clod::CLodLodHeightModeSettingName);
    setCLodLodHeightMode = settingsManager.getSettingSetter<org::clod::CLodLodHeightMode>(org::clod::CLodLodHeightModeSettingName);
    m_currentCLodLodHeightMode = getCLodLodHeightMode();
    observerSetting(m_currentCLodLodHeightMode, org::clod::CLodLodHeightModeSettingName);

    getCLodStreamingCpuUploadBudgetRequests = settingsManager.getSettingGetter<uint32_t>(org::clod::CLodStreamingCpuUploadBudgetSettingName);
    setCLodStreamingCpuUploadBudgetRequests = settingsManager.getSettingSetter<uint32_t>(org::clod::CLodStreamingCpuUploadBudgetSettingName);
    m_clodStreamingCpuUploadBudgetRequests = getCLodStreamingCpuUploadBudgetRequests();
    observerSetting(m_clodStreamingCpuUploadBudgetRequests, org::clod::CLodStreamingCpuUploadBudgetSettingName);

    getCLodStreamingEnableDirectStorage = settingsManager.getSettingGetter<bool>(org::clod::CLodStreamingEnableDirectStorageSettingName);
    setCLodStreamingEnableDirectStorage = settingsManager.getSettingSetter<bool>(org::clod::CLodStreamingEnableDirectStorageSettingName);
    m_clodStreamingEnableDirectStorage = getCLodStreamingEnableDirectStorage();
    observerSetting(m_clodStreamingEnableDirectStorage, org::clod::CLodStreamingEnableDirectStorageSettingName);

    // CLod's diagnostic buffers, looked up each frame.
    using org::clod::CLodDiagnosticBuffer;
    using org::clod::CLodDiagnosticBufferLookup;
    using org::clod::CLodDiagnosticVariant;
    m_telemetryQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::VisibilityBuffer, CLodDiagnosticBuffer::WorkGraphTelemetry);
    m_shadowTelemetryQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::Shadow, CLodDiagnosticBuffer::WorkGraphTelemetry);
    m_reyesTelemetryPhase1Query = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::VisibilityBuffer, CLodDiagnosticBuffer::ReyesTelemetryPhase1);
    m_reyesTelemetryPhase2Query = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::VisibilityBuffer, CLodDiagnosticBuffer::ReyesTelemetryPhase2);
    m_shadowReyesTelemetryPhase1Query = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::Shadow, CLodDiagnosticBuffer::ReyesTelemetryPhase1);
    m_visibleClustersQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::VisibilityBuffer, CLodDiagnosticBuffer::VisibleClusters);
    m_visibleCounterQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::VisibilityBuffer, CLodDiagnosticBuffer::VisibleClustersCounter);
    m_shadowVisibleClustersQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::Shadow, CLodDiagnosticBuffer::VisibleClusters);
    m_shadowVisibleCounterQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::Shadow, CLodDiagnosticBuffer::VisibleClustersCounter);
    m_shadowVirtualShadowStatsQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::Shadow, CLodDiagnosticBuffer::VirtualShadowStats);
    m_shadowVirtualShadowFrameQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::Shadow, CLodDiagnosticBuffer::VirtualShadowFrame);
    m_alphaDeepVisibilityCounterQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::AlphaBlend, CLodDiagnosticBuffer::DeepVisibilityCounter);
    m_alphaDeepVisibilityOverflowQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::AlphaBlend, CLodDiagnosticBuffer::DeepVisibilityOverflowCounter);
    m_alphaDeepVisibilityStatsQuery = CLodDiagnosticBufferLookup(CLodDiagnosticVariant::AlphaBlend, CLodDiagnosticBuffer::DeepVisibilityStats);
}

void CLodDebugPanel::Reset() {
    m_settingSubscriptions.clear();
    m_telemetryQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_visibleClustersQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_visibleCounterQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_alphaDeepVisibilityCounterQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_alphaDeepVisibilityOverflowQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_alphaDeepVisibilityStatsQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_reyesTelemetryPhase1Query = org::clod::CLodDiagnosticBufferLookup{};
    m_reyesTelemetryPhase2Query = org::clod::CLodDiagnosticBufferLookup{};
    m_shadowReyesTelemetryPhase1Query = org::clod::CLodDiagnosticBufferLookup{};
    m_shadowTelemetryQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_shadowVisibleCounterQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_shadowVisibleClustersQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_shadowVirtualShadowStatsQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_shadowVirtualShadowFrameQuery = org::clod::CLodDiagnosticBufferLookup{};
    m_initialized = false;
}

bool CLodDebugPanel::CapturePending() const {
    return m_clodTelemetry.capturePending ||
        m_clodTelemetry.captureStatsPending ||
        m_shadowClodTelemetry.capturePending ||
        m_shadowClodTelemetry.captureStatsPending;
}

void CLodDebugPanel::Draw(std::string_view name) {
    Initialize();
    if (name == kCLodTelemetryPanelName) {
        DrawTelemetry();
    }
    else if (name == kCLodCullingPanelName) {
        DrawCulling();
    }
    else if (name == kCLodRasterizationPanelName) {
        DrawRasterization();
    }
    else if (name == kCLodVirtualShadowsPanelName) {
        DrawVirtualShadows();
    }
}

void CLodDebugPanel::DrawCulling() {
    if (ImGui::Checkbox("CLod Frustum Culling", &m_clodFrustumCulling)) {
        setCLodFrustumCulling(m_clodFrustumCulling);
    }
    int clodCullingBackendIndex = static_cast<int>(m_clodCullingBackend);
    if (ImGui::Combo("CLod Culling Backend", &clodCullingBackendIndex, org::clod::CLodCullingBackendNames, org::clod::CLodCullingBackendCount)) {
        clodCullingBackendIndex = std::clamp(clodCullingBackendIndex, 0, org::clod::CLodCullingBackendCount - 1);
        m_clodCullingBackend = static_cast<org::clod::CLodCullingBackend>(clodCullingBackendIndex);
        setCLodCullingBackend(m_clodCullingBackend);
    }
    if (m_clodCullingBackend == org::clod::CLodCullingBackend::PureCompute) {
        static constexpr uint32_t kPureComputePhase2ExpansionFactors[] = { 1u, 2u, 4u, 8u, 16u, 32u, 64u };
        static constexpr const char* kPureComputePhase2ExpansionFactorLabels[] = { "1", "2", "4", "8", "16", "32", "64" };
        static constexpr int kPureComputePhase2ExpansionFactorCount =
            static_cast<int>(sizeof(kPureComputePhase2ExpansionFactors) / sizeof(kPureComputePhase2ExpansionFactors[0]));
        m_clodPureComputePhase2ExpansionFactor =
            org::clod::CLodNormalizePureComputePhase2ExpansionFactor(m_clodPureComputePhase2ExpansionFactor);
        int phase2ExpansionIndex = 0;
        for (int i = 0; i < kPureComputePhase2ExpansionFactorCount; ++i) {
            if (kPureComputePhase2ExpansionFactors[i] == m_clodPureComputePhase2ExpansionFactor) {
                phase2ExpansionIndex = i;
                break;
            }
        }
        if (ImGui::Combo(
                "Pure Compute Phase-2 Bucket Size",
                &phase2ExpansionIndex,
                kPureComputePhase2ExpansionFactorLabels,
                kPureComputePhase2ExpansionFactorCount)) {
            phase2ExpansionIndex = std::clamp(
                phase2ExpansionIndex,
                0,
                kPureComputePhase2ExpansionFactorCount - 1);
            m_clodPureComputePhase2ExpansionFactor = kPureComputePhase2ExpansionFactors[phase2ExpansionIndex];
            setCLodPureComputePhase2ExpansionFactor(m_clodPureComputePhase2ExpansionFactor);
        }
    }
    int visibleClusterCapacityM = static_cast<int>((m_clodVisibleClusterCapacity + 999999u) / 1000000u);
    if (ImGui::SliderInt("CLod Visible Cluster Capacity (M)", &visibleClusterCapacityM, 1, 30)) {
        const uint32_t capacity = static_cast<uint32_t>(std::clamp(visibleClusterCapacityM, 1, 30)) * 1000000u;
        m_clodVisibleClusterCapacity = std::clamp(
            capacity,
            org::clod::CLodMinVisibleClusterCapacity,
            org::clod::CLodMaxVisibleClusterCapacity);
        setCLodVisibleClusterCapacity(m_clodVisibleClusterCapacity);
    }
    DrawCLodLodHeightModeCombo();
    int clodCpuUploadBudget = static_cast<int>(std::min<uint32_t>(m_clodStreamingCpuUploadBudgetRequests, 4096u));
    if (ImGui::SliderInt("CLod CPU Upload Budget", &clodCpuUploadBudget, 1, 4096)) {
        m_clodStreamingCpuUploadBudgetRequests = static_cast<uint32_t>(std::max(clodCpuUploadBudget, 1));
        setCLodStreamingCpuUploadBudgetRequests(m_clodStreamingCpuUploadBudgetRequests);
    }
    if (ImGui::Checkbox("CLod Streaming DirectStorage", &m_clodStreamingEnableDirectStorage)) {
        setCLodStreamingEnableDirectStorage(m_clodStreamingEnableDirectStorage);
    }
}

void CLodDebugPanel::DrawRasterization() {
    int clodSoftwareRasterModeIndex = static_cast<int>(m_clodSoftwareRasterMode);
    if (ImGui::Combo("Visibility/Alpha SW Raster Mode", &clodSoftwareRasterModeIndex, org::clod::CLodSoftwareRasterModeNames, org::clod::CLodSoftwareRasterModeCount)) {
        clodSoftwareRasterModeIndex = std::clamp(clodSoftwareRasterModeIndex, 0, org::clod::CLodSoftwareRasterModeCount - 1);
        m_clodSoftwareRasterMode = static_cast<org::clod::CLodSoftwareRasterMode>(clodSoftwareRasterModeIndex);
        setCLodSoftwareRasterMode(m_clodSoftwareRasterMode);
    }
    int clodVSMRasterModeIndex = static_cast<int>(m_clodVSMRasterMode);
    if (ImGui::Combo("VSM Raster Mode", &clodVSMRasterModeIndex, org::clod::CLodVSMRasterModeNames, org::clod::CLodVSMRasterModeCount)) {
        clodVSMRasterModeIndex = std::clamp(clodVSMRasterModeIndex, 0, org::clod::CLodVSMRasterModeCount - 1);
        m_clodVSMRasterMode = static_cast<org::clod::CLodVSMRasterMode>(clodVSMRasterModeIndex);
        setCLodVSMRasterMode(m_clodVSMRasterMode);
    }
    int clodTransparencyModeIndex = static_cast<int>(m_clodTransparencyMode);
    if (ImGui::Combo("Transparency Mode", &clodTransparencyModeIndex, org::clod::CLodTransparencyModeNames, org::clod::CLodTransparencyModeCount)) {
        clodTransparencyModeIndex = std::clamp(clodTransparencyModeIndex, 0, org::clod::CLodTransparencyModeCount - 1);
        m_clodTransparencyMode = static_cast<org::clod::CLodTransparencyMode>(clodTransparencyModeIndex);
        setCLodTransparencyMode(m_clodTransparencyMode);
    }
    if (ImGui::Checkbox("Disable Reyes Tessellation / VSM Reyes Routing", &m_clodDisableReyesRasterization)) {
        setCLodDisableReyesRasterization(m_clodDisableReyesRasterization);
    }
    if (ImGui::Checkbox("Reyes Geometric Normal", &m_clodReyesGeometricNormal)) {
        setCLodReyesGeometricNormal(m_clodReyesGeometricNormal);
    }
    if (ImGui::SliderFloat("Reyes Object Normal Map Blend", &m_clodReyesObjectNormalMapBlend, 0.0f, 1.0f, "%.2f")) {
        m_clodReyesObjectNormalMapBlend = std::clamp(m_clodReyesObjectNormalMapBlend, 0.0f, 1.0f);
        setCLodReyesObjectNormalMapBlend(m_clodReyesObjectNormalMapBlend);
    }
    if (ImGui::SliderFloat("Reyes Terrain Normal Blend", &m_clodReyesTerrainNormalBlend, 0.0f, 1.0f, "%.2f")) {
        m_clodReyesTerrainNormalBlend = std::clamp(m_clodReyesTerrainNormalBlend, 0.0f, 1.0f);
        setCLodReyesTerrainNormalBlend(m_clodReyesTerrainNormalBlend);
    }
    if (ImGui::SliderInt("Reyes Terrain Normal Mip Bias", &m_clodReyesTerrainNormalMipBias, 0, static_cast<int>(br::render::kTerrainReyesNormalMipBiasMax))) {
        m_clodReyesTerrainNormalMipBias = std::clamp(
            m_clodReyesTerrainNormalMipBias,
            0,
            static_cast<int>(br::render::kTerrainReyesNormalMipBiasMax));
        setCLodReyesTerrainNormalMipBias(static_cast<uint32_t>(m_clodReyesTerrainNormalMipBias));
    }
    if (ImGui::SliderFloat("Reyes Dice Rate Pixels", &m_clodReyesDiceRatePixels, org::clod::CLodReyesDiceRatePixelsMin, org::clod::CLodReyesDiceRatePixelsMax, "%.3f")) {
        m_clodReyesDiceRatePixels = std::clamp(
            m_clodReyesDiceRatePixels,
            org::clod::CLodReyesDiceRatePixelsMin,
            org::clod::CLodReyesDiceRatePixelsMax);
        setCLodReyesDiceRatePixels(m_clodReyesDiceRatePixels);
    }
    if (ImGui::Checkbox("Reyes AABB Occlusion", &m_clodReyesUseAabbOcclusion)) {
        setCLodReyesUseAabbOcclusion(m_clodReyesUseAabbOcclusion);
    }
    bool forceTraversalDepthRoot = m_clodForceTraversalDepthRoot != org::clod::CLodForceTraversalDepthRootDisabled;
    if (ImGui::Checkbox("Force CLod Traversal Depth Root", &forceTraversalDepthRoot)) {
        m_clodForceTraversalDepthRoot = forceTraversalDepthRoot ? 0u : org::clod::CLodForceTraversalDepthRootDisabled;
        setCLodForceTraversalDepthRoot(m_clodForceTraversalDepthRoot);
    }
    if (forceTraversalDepthRoot) {
        int forcedDepth = static_cast<int>(std::min<uint32_t>(m_clodForceTraversalDepthRoot, 255u));
        if (ImGui::InputInt("Forced CLod Depth Root", &forcedDepth)) {
            forcedDepth = std::max(forcedDepth, 0);
            m_clodForceTraversalDepthRoot = static_cast<uint32_t>(forcedDepth);
            setCLodForceTraversalDepthRoot(m_clodForceTraversalDepthRoot);
        }
    }
}

void CLodDebugPanel::DrawVirtualShadows() {
    if (ImGui::Checkbox("Disable VSM Page Caching", &m_clodDisableVirtualShadowPageCaching)) {
        setCLodDisableVirtualShadowPageCaching(m_clodDisableVirtualShadowPageCaching);
    }
    int directionalLightClipmaps = static_cast<int>(m_numDirectionalLightCascades);
    if (ImGui::SliderInt("Directional VSM Clipmaps", &directionalLightClipmaps, 1, static_cast<int>(org::vsm::VsmMaxSupportedClipmapCount))) {
        directionalLightClipmaps = std::clamp(directionalLightClipmaps, 1, static_cast<int>(org::vsm::VsmMaxSupportedClipmapCount));
        m_numDirectionalLightCascades = static_cast<uint8_t>(directionalLightClipmaps);
        setNumDirectionalLightCascades(m_numDirectionalLightCascades);
    }
    static constexpr uint32_t kDirectionalVsmBackingResolutionOptions[] = {
        org::vsm::VsmMinBackingResolution,
        org::vsm::VsmMediumBackingResolution,
        org::vsm::VsmMaxBackingResolution,
    };
    static constexpr const char* kDirectionalVsmBackingResolutionLabels[] = {
        "4K",
        "8K",
        "16K",
    };
    int directionalVsmBackingResolutionIndex = 0;
    for (int optionIndex = 0; optionIndex < static_cast<int>(std::size(kDirectionalVsmBackingResolutionOptions)); ++optionIndex) {
        if (org::vsm::VsmSanitizeBackingResolution(m_clodDirectionalVirtualShadowMaxBackingResolution) ==
            kDirectionalVsmBackingResolutionOptions[optionIndex]) {
            directionalVsmBackingResolutionIndex = optionIndex;
            break;
        }
    }
    if (ImGui::Combo(
            "Directional VSM Backing Size",
            &directionalVsmBackingResolutionIndex,
            kDirectionalVsmBackingResolutionLabels,
            static_cast<int>(std::size(kDirectionalVsmBackingResolutionLabels)))) {
        directionalVsmBackingResolutionIndex = std::clamp(
            directionalVsmBackingResolutionIndex,
            0,
            static_cast<int>(std::size(kDirectionalVsmBackingResolutionOptions)) - 1);
        m_clodDirectionalVirtualShadowMaxBackingResolution =
            kDirectionalVsmBackingResolutionOptions[directionalVsmBackingResolutionIndex];
        setCLodDirectionalVirtualShadowMaxBackingResolution(m_clodDirectionalVirtualShadowMaxBackingResolution);

        const uint32_t backingMaxPhysicalPages = org::vsm::VsmMaxPhysicalPageCountFromBackingResolution(
            m_clodDirectionalVirtualShadowMaxBackingResolution);
        if (m_clodDirectionalVirtualShadowMaxPhysicalPages > backingMaxPhysicalPages) {
            m_clodDirectionalVirtualShadowMaxPhysicalPages = backingMaxPhysicalPages;
            setCLodDirectionalVirtualShadowMaxPhysicalPages(m_clodDirectionalVirtualShadowMaxPhysicalPages);
        }
    }
    const uint32_t backingMaxPhysicalPages = org::vsm::VsmMaxPhysicalPageCountFromBackingResolution(
        m_clodDirectionalVirtualShadowMaxBackingResolution);
    int maxPhysicalPages = static_cast<int>(m_clodDirectionalVirtualShadowMaxPhysicalPages);
    if (ImGui::SliderInt("Directional VSM Physical Pages", &maxPhysicalPages, 1, static_cast<int>(backingMaxPhysicalPages))) {
        maxPhysicalPages = std::clamp(maxPhysicalPages, 1, static_cast<int>(backingMaxPhysicalPages));
        m_clodDirectionalVirtualShadowMaxPhysicalPages = static_cast<uint32_t>(maxPhysicalPages);
    }
    // Each new count makes a new atlas: set it once the slider is let go.
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        setCLodDirectionalVirtualShadowMaxPhysicalPages(m_clodDirectionalVirtualShadowMaxPhysicalPages);
    }
    if (ImGui::Checkbox("Auto Directional VSM LOD Bias", &m_clodDirectionalVirtualShadowAutoLodBias)) {
        setCLodDirectionalVirtualShadowAutoLodBias(m_clodDirectionalVirtualShadowAutoLodBias);
    }
    // Texel density, as a bias in mips: +1 halves the shadow texels per unit length, -1 doubles them. The sun picks
    // its clip from distance to the camera, so this scales its density everywhere by the same factor. The sum with the
    // automatic bias stops at 0, where every clip is read up to its edge.
    if (ImGui::SliderFloat("Directional VSM Texel Density", &m_clodDirectionalVirtualShadowLodBias, -4.0f, 4.0f, "%+.2f mips")) {
        setCLodDirectionalVirtualShadowLodBias(m_clodDirectionalVirtualShadowLodBias);
    }
    ImGui::TextDisabled("  x%.2f texels per unit length%s", std::exp2(-m_clodDirectionalVirtualShadowLodBias),
        m_clodDirectionalVirtualShadowAutoLodBias ? ", before the automatic budget bias" : "");
    // A local light face's receivers each use the finest mip whose texels are at most this many screen pixels
    // wide (VsmLocalContinuousMip), so this is the shadow's on-screen texel size.
    float localTexelPixels = std::exp2(m_clodLocalVirtualShadowLodBias);
    if (ImGui::SliderFloat("Local VSM Texel Size", &localTexelPixels, 0.25f, 16.0f, "%.2f px", ImGuiSliderFlags_Logarithmic)) {
        localTexelPixels = std::clamp(localTexelPixels, 0.25f, 16.0f);
        m_clodLocalVirtualShadowLodBias = std::log2(localTexelPixels);
        setCLodLocalVirtualShadowLodBias(m_clodLocalVirtualShadowLodBias);
    }
    ImGui::TextDisabled("  at most this many screen pixels per shadow texel (%+.2f mips)", m_clodLocalVirtualShadowLodBias);
    if (ImGui::SliderFloat("Local VSM Moving-Light Coarsening", &m_clodLocalVirtualShadowMovingLodBias, 0.0f, 4.0f, "%+.2f mips")) {
        m_clodLocalVirtualShadowMovingLodBias = std::max(m_clodLocalVirtualShadowMovingLodBias, 0.0f);
        setCLodLocalVirtualShadowMovingLodBias(m_clodLocalVirtualShadowMovingLodBias);
    }
    if (ImGui::SliderFloat("Directional VSM Auto Bias Scale", &m_clodDirectionalVirtualShadowAutoLodBiasScale, 0.0f, 4.0f, "%.2f")) {
        m_clodDirectionalVirtualShadowAutoLodBiasScale = std::max(m_clodDirectionalVirtualShadowAutoLodBiasScale, 0.0f);
        setCLodDirectionalVirtualShadowAutoLodBiasScale(m_clodDirectionalVirtualShadowAutoLodBiasScale);
    }
    if (ImGui::Checkbox("Invalidate shadows on streaming upgrade", &m_clodDirectionalVirtualShadowPredictiveLodInvalidation)) {
        setCLodDirectionalVirtualShadowPredictiveLodInvalidation(m_clodDirectionalVirtualShadowPredictiveLodInvalidation);
    }
    {
        // Which light's virtual shadow map the VSM debug output views show. The list holds only lights that have
        // one: the sun first, then spot and point lights that cast shadows and won faces in the budget.
        auto& settings = SettingsManager::GetInstance();
        const auto indices = settings.getSettingGetter<std::vector<uint32_t>>(org::vsm::VsmDebugLightIndicesSettingName)();
        const auto labels = settings.getSettingGetter<std::vector<std::string>>(org::vsm::VsmDebugLightLabelsSettingName)();
        const uint32_t requested = settings.getSettingGetter<uint32_t>(org::vsm::VsmDebugLightSettingName)();
        const size_t count = (std::min)(indices.size(), labels.size());
        // The renderer shows the sun (the first entry) for the default or a light that lost its map.
        size_t shown = 0;
        for (size_t i = 0; i < count; ++i) {
            if (indices[i] == requested) {
                shown = i;
                break;
            }
        }
        if (count == 0) {
            ImGui::TextDisabled("VSM Debug Light: no light has a virtual shadow map");
        }
        else if (ImGui::BeginCombo("VSM Debug Light", labels[shown].c_str())) {
            for (size_t i = 0; i < count; ++i) {
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Selectable(labels[i].c_str(), i == shown)) {
                    settings.getSettingSetter<uint32_t>(org::vsm::VsmDebugLightSettingName)(indices[i]);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (count != 0 && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("The light the VSM debug outputs (Output panel) show. For a spot or point light, the "
                "clipmap views show the face's mips: preferred is the mip the receiver selects, sampled the one it "
                "read. Pixels the light does not reach show nothing.");
        }
        if (count == 1) {
            ImGui::TextDisabled("No spot or point light has a virtual shadow map: only shadow-casting ones get faces.");
        }
    }
    {
        // Page render budgets per frame (0: unlimited) and the upgrade cooldown. Read by the admission passes
        // each frame.
        auto& settings = SettingsManager::GetInstance();
        const auto uintSlider = [&](const char* label, const char* settingName, int maximum, const char* tooltip) {
            int value = static_cast<int>(settings.getSettingGetter<uint32_t>(settingName)());
            if (ImGui::SliderInt(label, &value, 0, maximum)) {
                settings.getSettingSetter<uint32_t>(settingName)(static_cast<uint32_t>(std::clamp(value, 0, maximum)));
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", tooltip);
            }
        };
        uintSlider("VSM Page Render Budget", org::vsm::VsmDirectionalPageRenderBudgetSettingName, 4096,
            "New and invalidated pages rendered per frame; the rest wait. 0 is unlimited.");
        uintSlider("VSM Upgrade Page Budget", org::vsm::VsmDirectionalUpgradePageRenderBudgetSettingName, 4096,
            "Pages re-rendered per frame for streaming upgrades; the rest stay pending. 0 is unlimited.");
        // Capped: at 30 frames, pages waited long enough for their refined groups to be streamed out, and the
        // tail re-requested and re-rendered them indefinitely.
        uintSlider("VSM Upgrade Cooldown (frames)", org::vsm::VsmUpgradeCooldownFramesSettingName, 16,
            "Frames a page waits after rendering before an upgrade renders it again. Pending upgrades are kept, "
            "so refinements arriving meanwhile share one re-render. 0 disables.");
    }
    {
        auto& settings = SettingsManager::GetInstance();
        float lightStep = settings.getSettingGetter<float>(org::vsm::VsmDirectionalLightStepDegreesSettingName)();
        if (ImGui::SliderFloat("Directional VSM Sun Step", &lightStep, 0.0f, 2.0f, "%.2f deg")) {
            settings.getSettingSetter<float>(org::vsm::VsmDirectionalLightStepDegreesSettingName)(org::vsm::SanitizeLightStepDegrees(lightStep));
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", "How far the sun turns before its cached shadows are rendered again from its new direction. "
                "0 follows it exactly, rendering every page again on each frame it moves.");
        }
    }
    if (ImGui::SliderFloat("Directional VSM Source Angle", &m_clodDirectionalVirtualShadowSourceAngleDegrees, 0.0f, 10.0f, "%.2f deg")) {
        m_clodDirectionalVirtualShadowSourceAngleDegrees = std::max(m_clodDirectionalVirtualShadowSourceAngleDegrees, 0.0f);
        setCLodDirectionalVirtualShadowSourceAngleDegrees(m_clodDirectionalVirtualShadowSourceAngleDegrees);
    }
    int smrtRayCountDirectional = static_cast<int>(m_clodDirectionalVirtualShadowSmrtRayCountDirectional);
    if (ImGui::SliderInt("Directional VSM SMRT Rays", &smrtRayCountDirectional, 0, 32)) {
        m_clodDirectionalVirtualShadowSmrtRayCountDirectional = static_cast<uint32_t>(std::max(smrtRayCountDirectional, 0));
        setCLodDirectionalVirtualShadowSmrtRayCountDirectional(m_clodDirectionalVirtualShadowSmrtRayCountDirectional);
    }
    int smrtSamplesPerRayDirectional = static_cast<int>(m_clodDirectionalVirtualShadowSmrtSamplesPerRayDirectional);
    if (ImGui::SliderInt("Directional VSM SMRT Samples/Ray", &smrtSamplesPerRayDirectional, 0, 16)) {
        m_clodDirectionalVirtualShadowSmrtSamplesPerRayDirectional = static_cast<uint32_t>(std::max(smrtSamplesPerRayDirectional, 0));
        setCLodDirectionalVirtualShadowSmrtSamplesPerRayDirectional(m_clodDirectionalVirtualShadowSmrtSamplesPerRayDirectional);
    }
    if (ImGui::SliderFloat(
            "Directional VSM SMRT Max Ray Angle",
            &m_clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees,
            0.0f,
            15.0f,
            "%.2f deg")) {
        m_clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees =
            std::max(m_clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees, 0.0f);
        setCLodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees(
            m_clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees);
    }
    if (ImGui::InputFloat(
            "Directional VSM SMRT Ray Length Scale",
            &m_clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional,
            0.0f,
            0.0f,
            "%.9g",
            ImGuiInputTextFlags_CharsScientific)) {
        m_clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional =
            std::max(m_clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional, 0.0f);
        setCLodDirectionalVirtualShadowSmrtRayLengthScaleDirectional(
            m_clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional);
    }
    if (ImGui::InputFloat(
            "Directional VSM SMRT Max Trace Distance (world units)",
            &m_clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld,
            0.0f,
            0.0f,
            "%.9g",
            ImGuiInputTextFlags_CharsScientific)) {
        m_clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld =
            std::max(m_clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld, 1.0f);
        setCLodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld(
            m_clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld);
    }
    if (ImGui::SliderFloat(
            "Directional VSM SMRT Max Lateral Drift (shadow texels)",
            &m_clodDirectionalVirtualShadowSmrtMaxLateralTexels,
            1.0f,
            256.0f,
            "%.1f",
            ImGuiSliderFlags_Logarithmic)) {
        m_clodDirectionalVirtualShadowSmrtMaxLateralTexels =
            std::max(m_clodDirectionalVirtualShadowSmrtMaxLateralTexels, 1.0f);
        setCLodDirectionalVirtualShadowSmrtMaxLateralTexels(
            m_clodDirectionalVirtualShadowSmrtMaxLateralTexels);
    }
    ImGui::SeparatorText("Adaptive Receiver Screen Trace");
    if (ImGui::Checkbox(
            "Enable VSM Receiver Screen Trace",
            &m_clodDirectionalVirtualShadowReceiverTraceEnabled)) {
        setCLodDirectionalVirtualShadowReceiverTraceEnabled(
            m_clodDirectionalVirtualShadowReceiverTraceEnabled);
    }
    int receiverTraceSampleCount =
        static_cast<int>(m_clodDirectionalVirtualShadowReceiverTraceSampleCount);
    if (ImGui::SliderInt(
            "VSM Receiver Trace Samples",
            &receiverTraceSampleCount,
            1,
            32)) {
        m_clodDirectionalVirtualShadowReceiverTraceSampleCount =
            static_cast<uint32_t>(std::clamp(receiverTraceSampleCount, 1, 32));
        setCLodDirectionalVirtualShadowReceiverTraceSampleCount(
            m_clodDirectionalVirtualShadowReceiverTraceSampleCount);
    }
    if (ImGui::InputFloat(
            "VSM Receiver Trace Max Distance (world units)",
            &m_clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld,
            0.0f,
            0.0f,
            "%.9g",
            ImGuiInputTextFlags_CharsScientific)) {
        m_clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld =
            std::max(m_clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld, 1.0f);
        setCLodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld(
            m_clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld);
    }
    if (ImGui::SliderFloat(
            "VSM Receiver Trace Uncertainty",
            &m_clodDirectionalVirtualShadowReceiverTraceUncertaintyScale,
            0.25f,
            8.0f,
            "%.2f pixels")) {
        m_clodDirectionalVirtualShadowReceiverTraceUncertaintyScale =
            std::max(m_clodDirectionalVirtualShadowReceiverTraceUncertaintyScale, 0.0f);
        setCLodDirectionalVirtualShadowReceiverTraceUncertaintyScale(
            m_clodDirectionalVirtualShadowReceiverTraceUncertaintyScale);
    }
    if (ImGui::SliderFloat(
            "VSM Trace Depth Safety",
            &m_clodDirectionalVirtualShadowReceiverTraceDepthSafetyScale,
            0.0f,
            16.0f,
            "%.2f pixels")) {
        m_clodDirectionalVirtualShadowReceiverTraceDepthSafetyScale =
            std::max(m_clodDirectionalVirtualShadowReceiverTraceDepthSafetyScale, 0.0f);
        setCLodDirectionalVirtualShadowReceiverTraceDepthSafetyScale(
            m_clodDirectionalVirtualShadowReceiverTraceDepthSafetyScale);
    }
    ImGui::TextDisabled(
        "Receiver escape is tested independently for every randomized SMRT ray.");
    const org::vsm::VsmResolutionConfig virtualShadowConfig =
        org::clod::CLodVirtualShadowBuildRuntimeResolutionConfig();
    const float budgetDirectionalLodBias = m_clodDirectionalVirtualShadowAutoLodBias
        ? org::vsm::VsmAutomaticDirectionalLodBiasFromBudget(
            virtualShadowConfig.maxPhysicalPages,
            m_clodDirectionalVirtualShadowAutoLodBiasScale)
        : 0.0f;
    ImGui::Text(
        "Directional VSM Virtual Space: %u x %u pages (%u texels/page, fixed 16K)",
        org::vsm::VsmFixedVirtualPageCountPerAxis,
        org::vsm::VsmFixedVirtualPageCountPerAxis,
        org::vsm::VsmPhysicalPageSize);
    ImGui::Text(
        "Directional VSM Backing Cap: %u x %u texels (%u pages max)",
        org::vsm::VsmSanitizeBackingResolution(m_clodDirectionalVirtualShadowMaxBackingResolution),
        org::vsm::VsmSanitizeBackingResolution(m_clodDirectionalVirtualShadowMaxBackingResolution),
        backingMaxPhysicalPages);
    ImGui::Text(
        "Directional VSM Physical Atlas: %u x %u pages (%u total)",
        virtualShadowConfig.physicalAtlasPagesWide,
        virtualShadowConfig.physicalAtlasPagesHigh,
        virtualShadowConfig.maxPhysicalPages);
    ImGui::Text(
        "Directional VSM Bias: manual=%.2f budgetBase=%.2f configured=%.2f",
        m_clodDirectionalVirtualShadowLodBias,
        budgetDirectionalLodBias,
        virtualShadowConfig.directionalLodBias);
    ImGui::Text(
        "Directional VSM SMRT: angle=%.2f deg rays=%u samples/ray=%u maxRayAngle=%.2f deg rayLengthScale=%.2f",
        m_clodDirectionalVirtualShadowSourceAngleDegrees,
        m_clodDirectionalVirtualShadowSmrtRayCountDirectional,
        m_clodDirectionalVirtualShadowSmrtSamplesPerRayDirectional,
        m_clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees,
        m_clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional);
    ImGui::Text(
        "Directional VSM SMRT distance: %.1f base, %.1f effective world units",
        m_clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld,
        m_clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld *
            m_clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional);
    ImGui::Text(
        "Receiver trace: %s, %u samples, %.1f world-unit cap",
        m_clodDirectionalVirtualShadowReceiverTraceEnabled ? "enabled" : "disabled",
        m_clodDirectionalVirtualShadowReceiverTraceSampleCount,
        m_clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld);
}

void CLodDebugPanel::TryFinalizeCLodCaptureStats(CLodWorkGraphCaptureState& captureState, uint64_t captureId, const char* captureLabel) {
    if (!captureState.captureStatsPending || captureState.captureStatsId != captureId) {
        return;
    }

    if (!captureState.captureHasPendingCounter || !captureState.captureHasPendingClusters) {
        return;
    }

    const uint32_t requestedCount = captureState.capturePendingVisibleCount;
    const uint32_t availableCount = static_cast<uint32_t>(captureState.capturePendingClusters.size());
    const uint32_t decodeCount = (std::min)(requestedCount, availableCount);

    std::unordered_map<uint32_t, uint32_t> viewHistogram;
    std::unordered_map<uint32_t, uint32_t> instanceHistogram;
    std::unordered_set<uint64_t> uniqueMeshlets;

    viewHistogram.reserve(16);
    instanceHistogram.reserve(512);
    uniqueMeshlets.reserve(decodeCount > 0 ? decodeCount : 1);

    for (uint32_t i = 0; i < decodeCount; ++i) {
        const org::clod::VisibleCluster& cluster = captureState.capturePendingClusters[i];
        viewHistogram[cluster.viewID]++;
        instanceHistogram[cluster.instanceID]++;
        const uint64_t key = (static_cast<uint64_t>(cluster.instanceID) << 32ull) | ((static_cast<uint64_t>(cluster.pageAddress) << 14ull) ^ cluster.localMeshletIndex);
        uniqueMeshlets.insert(key);
    }

    CLodCaptureStats stats{};
    stats.visibleClusterCount = decodeCount;
    stats.uniqueViews = static_cast<uint32_t>(viewHistogram.size());
    stats.uniqueInstances = static_cast<uint32_t>(instanceHistogram.size());
    stats.uniqueMeshlets = static_cast<uint32_t>(uniqueMeshlets.size());

    for (const auto& [_, count] : viewHistogram) {
        stats.maxClustersPerView = (std::max)(stats.maxClustersPerView, count);
    }
    for (const auto& [_, count] : instanceHistogram) {
        stats.maxClustersPerInstance = (std::max)(stats.maxClustersPerInstance, count);
    }

    if (stats.uniqueViews > 0) {
        stats.avgClustersPerView = static_cast<float>(decodeCount) / static_cast<float>(stats.uniqueViews);
    }
    if (stats.uniqueInstances > 0) {
        stats.avgClustersPerInstance = static_cast<float>(decodeCount) / static_cast<float>(stats.uniqueInstances);
    }
    if (decodeCount > 0) {
        stats.dominantViewPercent = 100.0f * static_cast<float>(stats.maxClustersPerView) / static_cast<float>(decodeCount);
        stats.dominantInstancePercent = 100.0f * static_cast<float>(stats.maxClustersPerInstance) / static_cast<float>(decodeCount);
    }

    captureState.captureStats = stats;
    captureState.captureStatsAvailable = true;
    captureState.captureStatsPending = false;

    spdlog::info(
        "{} stats capture: visible={}, views={}, instances={}, uniqueMeshlets={}, maxPerView={}, maxPerInstance={}",
        captureLabel,
        stats.visibleClusterCount,
        stats.uniqueViews,
        stats.uniqueInstances,
        stats.uniqueMeshlets,
        stats.maxClustersPerView,
        stats.maxClustersPerInstance);
}

void CLodDebugPanel::TryFinalizeCLodAlphaTelemetryCapture(uint64_t captureId) {
    if (!m_clodAlphaTelemetryCapturePending || m_clodAlphaTelemetryCaptureId != captureId) {
        return;
    }

    if (!m_clodAlphaTelemetryHasPendingNodeCount ||
        !m_clodAlphaTelemetryHasPendingOverflow ||
        !m_clodAlphaTelemetryHasPendingStats) {
        return;
    }

    m_clodAlphaNodeCount = m_clodAlphaTelemetryPendingNodeCount;
    m_clodAlphaOverflowCount = m_clodAlphaTelemetryPendingOverflow;
    m_clodAlphaStats = m_clodAlphaTelemetryPendingStats;
    m_clodAlphaTelemetryHasData = true;
    m_clodAlphaTelemetryCapturePending = false;
    m_clodAlphaTelemetryStatus = "Alpha capture completed.";

    spdlog::info(
        "CLod alpha telemetry: nodes={}, overflow={}, truncatedPixels={}, truncatedNodes={}, resolvedSamples={}, maxRaw={}, maxResolved={}",
        m_clodAlphaNodeCount,
        m_clodAlphaOverflowCount,
        m_clodAlphaStats.truncatedPixelCount,
        m_clodAlphaStats.truncatedNodeCount,
        m_clodAlphaStats.totalResolvedSamples,
        m_clodAlphaStats.maxRawNodeCount,
        m_clodAlphaStats.maxResolvedSamples);
}

void CLodDebugPanel::TryFinalizeCLodReyesTelemetryCapture(uint64_t captureId) {
    if (!m_clodReyesTelemetryCapturePending || m_clodReyesTelemetryCaptureId != captureId) {
        return;
    }

    if (!m_clodReyesTelemetryHasPendingPhase1 || !m_clodReyesTelemetryHasPendingPhase2) {
        return;
    }

    m_clodReyesTelemetryPhase1 = m_clodReyesTelemetryPendingPhase1;
    m_clodReyesTelemetryPhase2 = m_clodReyesTelemetryPendingPhase2;
    m_clodReyesTelemetryHasData = true;
    m_clodReyesTelemetryCapturePending = false;
    m_clodReyesTelemetryCaptureCount++;
    m_clodReyesTelemetryStatus = "Reyes capture completed.";

    spdlog::info(
        "Reyes telemetry capture: phase1 input={} owned={} bypass={} totalDice={} splitDepth={} rasterizedPatches={} rasterizedMicros={} | phase2 input={} owned={} bypass={} totalDice={} splitDepth={} rasterizedPatches={} rasterizedMicros={}",
        m_clodReyesTelemetryPhase1.visibleClusterInputCount,
        m_clodReyesTelemetryPhase1.ownedClusterOutputCount,
        m_clodReyesTelemetryPhase1.fullClusterOutputCount,
        m_clodReyesTelemetryPhase1.immediateDiceQueueEntryCount + m_clodReyesTelemetryPhase1.finalDiceQueueEntryCount,
        m_clodReyesTelemetryPhase1.deepestSplitLevelReached,
        m_clodReyesTelemetryPhase1.patchRasterizedPatchCount,
        m_clodReyesTelemetryPhase1.patchRasterizedMicroTriangleCount,
        m_clodReyesTelemetryPhase2.visibleClusterInputCount,
        m_clodReyesTelemetryPhase2.ownedClusterOutputCount,
        m_clodReyesTelemetryPhase2.fullClusterOutputCount,
        m_clodReyesTelemetryPhase2.immediateDiceQueueEntryCount + m_clodReyesTelemetryPhase2.finalDiceQueueEntryCount,
        m_clodReyesTelemetryPhase2.deepestSplitLevelReached,
        m_clodReyesTelemetryPhase2.patchRasterizedPatchCount,
        m_clodReyesTelemetryPhase2.patchRasterizedMicroTriangleCount);
}

void CLodDebugPanel::TryFinalizeCLodVirtualShadowCapture(uint64_t captureId) {
    if (!m_shadowVirtualShadowTelemetry.capturePending || m_shadowVirtualShadowTelemetry.captureId != captureId) {
        return;
    }

    if (!m_shadowVirtualShadowTelemetry.captureHasPendingStats || !m_shadowVirtualShadowTelemetry.captureHasPendingFrame) {
        return;
    }

    m_shadowVirtualShadowTelemetry.capturePending = false;
    m_shadowVirtualShadowTelemetry.hasData = true;
    m_shadowVirtualShadowTelemetry.captureCount++;
    m_shadowVirtualShadowTelemetry.status = "Capture completed.";
}

void CLodDebugPanel::DrawTelemetry() {
    org::Resource* clodTelemetryResource = nullptr;
    org::Resource* shadowClodTelemetryResource = nullptr;
    org::Resource* reyesTelemetryPhase1Resource = nullptr;
    org::Resource* reyesTelemetryPhase2Resource = nullptr;
    org::Resource* shadowReyesTelemetryPhase1Resource = nullptr;
    org::Resource* clodVisibleClustersResource = nullptr;
    org::Resource* clodVisibleCounterResource = nullptr;
    org::Resource* shadowClodVisibleClustersResource = nullptr;
    org::Resource* shadowClodVisibleCounterResource = nullptr;
    org::Resource* shadowVirtualShadowStatsResource = nullptr;
    org::Resource* shadowVirtualShadowFrameResource = nullptr;
    org::Resource* alphaNodeCounterResource = nullptr;
    org::Resource* alphaOverflowCounterResource = nullptr;
    org::Resource* alphaStatsResource = nullptr;
    {
        clodTelemetryResource = m_telemetryQuery.Find().get();
        shadowClodTelemetryResource = m_shadowTelemetryQuery.Find().get();
        reyesTelemetryPhase1Resource = m_reyesTelemetryPhase1Query.Find().get();
        reyesTelemetryPhase2Resource = m_reyesTelemetryPhase2Query.Find().get();
        shadowReyesTelemetryPhase1Resource = m_shadowReyesTelemetryPhase1Query.Find().get();
        clodVisibleClustersResource = m_visibleClustersQuery.Find().get();
        clodVisibleCounterResource = m_visibleCounterQuery.Find().get();
        shadowClodVisibleClustersResource = m_shadowVisibleClustersQuery.Find().get();
        shadowClodVisibleCounterResource = m_shadowVisibleCounterQuery.Find().get();
        shadowVirtualShadowStatsResource = m_shadowVirtualShadowStatsQuery.Find().get();
        shadowVirtualShadowFrameResource = m_shadowVirtualShadowFrameQuery.Find().get();
        alphaNodeCounterResource = m_alphaDeepVisibilityCounterQuery.Find().get();
        alphaOverflowCounterResource = m_alphaDeepVisibilityOverflowQuery.Find().get();
        alphaStatsResource = m_alphaDeepVisibilityStatsQuery.Find().get();
    }

    const bool captureStatsResourcesReady = (clodVisibleClustersResource != nullptr) && (clodVisibleCounterResource != nullptr);
    const bool shadowCaptureStatsResourcesReady = (shadowClodVisibleClustersResource != nullptr) && (shadowClodVisibleCounterResource != nullptr);
    const bool alphaCaptureResourcesReady =
        (alphaNodeCounterResource != nullptr) &&
        (alphaOverflowCounterResource != nullptr) &&
        (alphaStatsResource != nullptr);
    const bool reyesCaptureResourcesReady =
        (reyesTelemetryPhase1Resource != nullptr) &&
        (reyesTelemetryPhase2Resource != nullptr);
    const bool shadowReyesCaptureResourcesReady =
        (shadowReyesTelemetryPhase1Resource != nullptr);
    auto* readbackService = m_graphAvailable ? br::GetReadbackCaptureService() : nullptr;
    const bool canCapture =
        (clodTelemetryResource != nullptr) &&
        (readbackService != nullptr) &&
        (!m_clodTelemetry.capturePending) &&
        (!m_clodTelemetry.captureStatsPending);
    const bool canCaptureShadow =
        (shadowClodTelemetryResource != nullptr) &&
        (readbackService != nullptr) &&
        (!m_shadowClodTelemetry.capturePending) &&
        (!m_shadowClodTelemetry.captureStatsPending);
    const bool canCaptureVirtualShadow =
        (shadowVirtualShadowStatsResource != nullptr) &&
        (shadowVirtualShadowFrameResource != nullptr) &&
        (readbackService != nullptr) &&
        (!m_shadowVirtualShadowTelemetry.capturePending);
    const bool canCaptureReyes = reyesCaptureResourcesReady && (readbackService != nullptr) && (!m_clodReyesTelemetryCapturePending);
    const bool canCaptureShadowReyes = shadowReyesCaptureResourcesReady && (readbackService != nullptr) && (!m_shadowClodReyesTelemetryCapturePending);
    const bool canCaptureAlpha = alphaCaptureResourcesReady && (readbackService != nullptr) && (!m_clodAlphaTelemetryCapturePending);

    if (!captureStatsResourcesReady) {
        ImGui::TextDisabled("Primary extended stats unavailable: visible cluster resources not found.");
    }
    if (!shadowCaptureStatsResourcesReady) {
        ImGui::TextDisabled("Shadow extended stats unavailable: visible cluster resources not found.");
    }

    if (!canCapture) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Capture CLod Primary Metrics")) {
        m_clodTelemetry.capturePending = true;
        m_clodTelemetry.status = "Capture requested.";

        const bool requestCaptureStats = captureStatsResourcesReady;
        if (requestCaptureStats) {
            m_clodTelemetry.captureStatsPending = true;
            m_clodTelemetry.captureStatsId++;
            m_clodTelemetry.captureHasPendingCounter = false;
            m_clodTelemetry.captureHasPendingClusters = false;
            m_clodTelemetry.capturePendingVisibleCount = 0;
            m_clodTelemetry.capturePendingClusters.clear();
        }

        if (readbackService) {
            readbackService->RequestGraphResourceCapture(
                "CLodOpaque::RasterizeClustersPass2",
                org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::WorkGraphTelemetry),
                org::RangeSpec{},
                [this](br::ReadbackCaptureResult&& result) {
                m_clodTelemetry.capturePending = false;

                constexpr size_t telemetryBytes = sizeof(uint32_t) * static_cast<size_t>(org::clod::CLodWorkGraphCounterCount);
                if (result.data.size() < telemetryBytes) {
                    m_clodTelemetry.status = "Capture failed: telemetry payload too small.";
                    spdlog::warn("CLod telemetry capture payload too small ({} bytes).", result.data.size());
                    return;
                }

                org::clod::CLodWorkGraphTelemetryCounters decoded{};
                std::memcpy(decoded.counters.data(), result.data.data(), telemetryBytes);

                m_clodTelemetry.counters = decoded;
                m_clodTelemetry.hasData = true;
                m_clodTelemetry.captureCount++;
                m_clodTelemetry.status = "Capture completed.";

                auto counter = [&](org::clod::CLodWorkGraphCounterIndex idx) -> uint32_t {
                    return decoded.counters[static_cast<size_t>(idx)];
                    };

                const uint32_t objectThreads = counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullThreads);
                const uint32_t objectActive = counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullInRangeThreads);
                const uint32_t traverseThreads = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesThreads);
                const uint32_t traverseActive = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesActiveChildThreads);
                const uint32_t clusterThreads = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullThreads);
                const uint32_t clusterActive = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullInRangeThreads);
                const uint32_t visibleWrites = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullVisibleClusterWrites);
                const uint32_t bucketDispatchRecords = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullBucketRecordsDispatched);
                const uint32_t denseExpansionBuckets = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullDenseExpansionBuckets);
                const uint32_t denseClustersDispatched = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullDenseClustersDispatched);
                const uint32_t replayNodeInput = counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayNodeInputRecords);
                const uint32_t replayMeshletInput = counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayMeshletInputRecords);
                const uint32_t voxelLeaves = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelLeafRecords);
                const uint32_t voxelRejected = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRejectedByErrorRecords);
                const uint32_t voxelHits = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelSegmentPageHits);
                const uint32_t voxelMisses = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelSegmentPageMisses);
                const uint32_t voxelRasterWork = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRasterWorkRecords);
                const uint32_t voxelRasterDropped = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRasterWorkDropped);
                const uint32_t sortHistInputs = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramInputs);
                const uint32_t sortHistVoxels = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramVoxelSkipped);
                const uint32_t sortHistTriangles = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramTriangleContributors);
                const uint32_t sortCompactInputs = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionInputs);
                const uint32_t sortCompactVoxels = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionVoxelSkipped);
                const uint32_t sortCompactTriangles = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionTriangleEmitted);
                const uint32_t rasterGroups = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderGroups);
                const uint32_t rasterInRange = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInRange);
                const uint32_t rasterInitFailed = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailed);
                const uint32_t rasterOutputTris = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderOutputTriangles);
                const char* clusterDispatchMode = (denseExpansionBuckets > 0u || denseClustersDispatched > 0u)
                    ? ((bucketDispatchRecords > 0u) ? "mixed" : "dense")
                    : "bucketed";

                spdlog::info(
                    "CLod WG telemetry: ObjectCull {}/{} active, Traverse {}/{} active-child, voxel(leaves={}, rejected={}, descHit={}, descMiss={}, rasterWork={}, rasterDrop={}), ClusterCull[{}] {}/{} in-range, visible writes {}, dispatch(bucket={}, denseBuckets={}, denseClusters={}), replay(node={}, meshlet={}), sort(hist input={}, hist voxels={}, hist tris={}, compact input={}, compact voxels={}, compact tris={}), raster(groups={}, inRange={}, initFail={}, outTris={})",
                    objectActive,
                    objectThreads,
                    traverseActive,
                    traverseThreads,
                    voxelLeaves,
                    voxelRejected,
                    voxelHits,
                    voxelMisses,
                    voxelRasterWork,
                    voxelRasterDropped,
                    clusterDispatchMode,
                    clusterActive,
                    clusterThreads,
                    visibleWrites,
                    bucketDispatchRecords,
                    denseExpansionBuckets,
                    denseClustersDispatched,
                    replayNodeInput,
                    replayMeshletInput,
                    sortHistInputs,
                    sortHistVoxels,
                    sortHistTriangles,
                    sortCompactInputs,
                    sortCompactVoxels,
                    sortCompactTriangles,
                    rasterGroups,
                    rasterInRange,
                    rasterInitFailed,
                    rasterOutputTris);
                });

        }

        if (requestCaptureStats) {
            const uint64_t captureId = m_clodTelemetry.captureStatsId;

            if (readbackService) {
                readbackService->RequestGraphResourceCapture(
                    "CLodOpaque::HierarchicalCullingPass2",
                    org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::VisibleClustersCounter),
                    org::RangeSpec{},
                    [this, captureId](br::ReadbackCaptureResult&& result) {
                    if (!m_clodTelemetry.captureStatsPending || m_clodTelemetry.captureStatsId != captureId) {
                        return;
                    }

                    if (result.data.size() < sizeof(uint32_t)) {
                        m_clodTelemetry.status = "Capture failed: visible counter payload too small.";
                        m_clodTelemetry.captureStatsPending = false;
                        return;
                    }

                    std::memcpy(&m_clodTelemetry.capturePendingVisibleCount, result.data.data(), sizeof(uint32_t));
                    m_clodTelemetry.captureHasPendingCounter = true;
                    TryFinalizeCLodCaptureStats(m_clodTelemetry, captureId, "CLod primary WG");
                    });

                readbackService->RequestGraphResourceCapture(
                    "CLodOpaque::HierarchicalCullingPass2",
                    org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::VisibleClusters),
                    org::RangeSpec{},
                    [this, captureId](br::ReadbackCaptureResult&& result) {
                    if (!m_clodTelemetry.captureStatsPending || m_clodTelemetry.captureStatsId != captureId) {
                        return;
                    }

                    const size_t clusterBytes = org::clod::PackedVisibleClusterStrideBytes;
                    const size_t count = result.data.size() / clusterBytes;
                    m_clodTelemetry.capturePendingClusters.resize(count);
                    if (count > 0) {
                        const std::byte* rawClusters = result.data.data();
                        for (size_t i = 0; i < count; ++i) {
                            m_clodTelemetry.capturePendingClusters[i] = org::clod::DecodePackedVisibleCluster(rawClusters + i * clusterBytes);
                        }
                    }

                    m_clodTelemetry.captureHasPendingClusters = true;
                    TryFinalizeCLodCaptureStats(m_clodTelemetry, captureId, "CLod primary WG");
                    });
            }

            m_clodTelemetry.status = "Capture requested (extended stats).";
        }
    }
    if (!canCapture) {
        ImGui::EndDisabled();
    }

    ImGui::SameLine();
    ImGui::Text("Primary Status: %s", m_clodTelemetry.status.c_str());

    if (!canCaptureShadow) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Capture CLod Shadow Metrics")) {
        m_shadowClodTelemetry.capturePending = true;
        m_shadowClodTelemetry.status = "Capture requested.";

        const bool requestCaptureStats = shadowCaptureStatsResourcesReady;
        if (requestCaptureStats) {
            m_shadowClodTelemetry.captureStatsPending = true;
            m_shadowClodTelemetry.captureStatsId++;
            m_shadowClodTelemetry.captureHasPendingCounter = false;
            m_shadowClodTelemetry.captureHasPendingClusters = false;
            m_shadowClodTelemetry.capturePendingVisibleCount = 0;
            m_shadowClodTelemetry.capturePendingClusters.clear();
        }

        if (readbackService) {
            readbackService->RequestGraphResourceCapture(
                "CLodShadow::RasterizeClustersPass1",
                org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::WorkGraphTelemetry),
                org::RangeSpec{},
                [this](br::ReadbackCaptureResult&& result) {
                m_shadowClodTelemetry.capturePending = false;

                constexpr size_t telemetryBytes = sizeof(uint32_t) * static_cast<size_t>(org::clod::CLodWorkGraphCounterCount);
                if (result.data.size() < telemetryBytes) {
                    m_shadowClodTelemetry.status = "Capture failed: telemetry payload too small.";
                    spdlog::warn("CLod shadow telemetry capture payload too small ({} bytes).", result.data.size());
                    return;
                }

                org::clod::CLodWorkGraphTelemetryCounters decoded{};
                std::memcpy(decoded.counters.data(), result.data.data(), telemetryBytes);

                m_shadowClodTelemetry.counters = decoded;
                m_shadowClodTelemetry.hasData = true;
                m_shadowClodTelemetry.captureCount++;
                m_shadowClodTelemetry.status = "Capture completed.";

                auto counter = [&](org::clod::CLodWorkGraphCounterIndex idx) -> uint32_t {
                    return decoded.counters[static_cast<size_t>(idx)];
                    };

                const uint32_t objectThreads = counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullThreads);
                const uint32_t objectActive = counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullInRangeThreads);
                const uint32_t traverseThreads = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesThreads);
                const uint32_t traverseActive = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesActiveChildThreads);
                const uint32_t clusterThreads = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullThreads);
                const uint32_t clusterActive = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullInRangeThreads);
                const uint32_t visibleWrites = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullVisibleClusterWrites);
                const uint32_t bucketDispatchRecords = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullBucketRecordsDispatched);
                const uint32_t denseExpansionBuckets = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullDenseExpansionBuckets);
                const uint32_t denseClustersDispatched = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullDenseClustersDispatched);
                const uint32_t replayNodeInput = counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayNodeInputRecords);
                const uint32_t replayMeshletInput = counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayMeshletInputRecords);
                const uint32_t voxelLeaves = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelLeafRecords);
                const uint32_t voxelRejected = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRejectedByErrorRecords);
                const uint32_t voxelHits = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelSegmentPageHits);
                const uint32_t voxelMisses = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelSegmentPageMisses);
                const uint32_t voxelRasterWork = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRasterWorkRecords);
                const uint32_t voxelRasterDropped = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRasterWorkDropped);
                const uint32_t sortHistInputs = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramInputs);
                const uint32_t sortHistVoxels = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramVoxelSkipped);
                const uint32_t sortHistTriangles = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramTriangleContributors);
                const uint32_t sortCompactInputs = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionInputs);
                const uint32_t sortCompactVoxels = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionVoxelSkipped);
                const uint32_t sortCompactTriangles = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionTriangleEmitted);
                const uint32_t rasterGroups = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderGroups);
                const uint32_t rasterInRange = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInRange);
                const uint32_t rasterInitFailed = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailed);
                const uint32_t rasterOutputTris = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderOutputTriangles);
                const char* clusterDispatchMode = (denseExpansionBuckets > 0u || denseClustersDispatched > 0u)
                    ? ((bucketDispatchRecords > 0u) ? "mixed" : "dense")
                    : "bucketed";

                spdlog::info(
                    "CLod shadow WG telemetry: ObjectCull {}/{} active, Traverse {}/{} active-child, voxel(leaves={}, rejected={}, descHit={}, descMiss={}, rasterWork={}, rasterDrop={}), ClusterCull[{}] {}/{} in-range, visible writes {}, dispatch(bucket={}, denseBuckets={}, denseClusters={}), replay(node={}, meshlet={}), sort(hist input={}, hist voxels={}, hist tris={}, compact input={}, compact voxels={}, compact tris={}), raster(groups={}, inRange={}, initFail={}, outTris={})",
                    objectActive,
                    objectThreads,
                    traverseActive,
                    traverseThreads,
                    voxelLeaves,
                    voxelRejected,
                    voxelHits,
                    voxelMisses,
                    voxelRasterWork,
                    voxelRasterDropped,
                    clusterDispatchMode,
                    clusterActive,
                    clusterThreads,
                    visibleWrites,
                    bucketDispatchRecords,
                    denseExpansionBuckets,
                    denseClustersDispatched,
                    replayNodeInput,
                    replayMeshletInput,
                    sortHistInputs,
                    sortHistVoxels,
                    sortHistTriangles,
                    sortCompactInputs,
                    sortCompactVoxels,
                    sortCompactTriangles,
                    rasterGroups,
                    rasterInRange,
                    rasterInitFailed,
                    rasterOutputTris);
                });

        }

        if (requestCaptureStats) {
            const uint64_t captureId = m_shadowClodTelemetry.captureStatsId;

            if (readbackService) {
                readbackService->RequestGraphResourceCapture(
                    "CLodShadow::HierarchicalCullingPass1",
                    org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::VisibleClustersCounter),
                    org::RangeSpec{},
                    [this, captureId](br::ReadbackCaptureResult&& result) {
                    if (!m_shadowClodTelemetry.captureStatsPending || m_shadowClodTelemetry.captureStatsId != captureId) {
                        return;
                    }

                    if (result.data.size() < sizeof(uint32_t)) {
                        m_shadowClodTelemetry.status = "Capture failed: visible counter payload too small.";
                        m_shadowClodTelemetry.captureStatsPending = false;
                        return;
                    }

                    std::memcpy(&m_shadowClodTelemetry.capturePendingVisibleCount, result.data.data(), sizeof(uint32_t));
                    m_shadowClodTelemetry.captureHasPendingCounter = true;
                    TryFinalizeCLodCaptureStats(m_shadowClodTelemetry, captureId, "CLod shadow WG");
                    });

                readbackService->RequestGraphResourceCapture(
                    "CLodShadow::HierarchicalCullingPass1",
                    org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::VisibleClusters),
                    org::RangeSpec{},
                    [this, captureId](br::ReadbackCaptureResult&& result) {
                    if (!m_shadowClodTelemetry.captureStatsPending || m_shadowClodTelemetry.captureStatsId != captureId) {
                        return;
                    }

                    const size_t clusterBytes = org::clod::PackedVisibleClusterStrideBytes;
                    const size_t count = result.data.size() / clusterBytes;
                    m_shadowClodTelemetry.capturePendingClusters.resize(count);
                    if (count > 0) {
                        const std::byte* rawClusters = result.data.data();
                        for (size_t i = 0; i < count; ++i) {
                            m_shadowClodTelemetry.capturePendingClusters[i] = org::clod::DecodePackedVisibleCluster(rawClusters + i * clusterBytes);
                        }
                    }

                    m_shadowClodTelemetry.captureHasPendingClusters = true;
                    TryFinalizeCLodCaptureStats(m_shadowClodTelemetry, captureId, "CLod shadow WG");
                    });
            }

            m_shadowClodTelemetry.status = "Capture requested (extended stats).";
        }
    }
    if (!canCaptureShadow) {
        ImGui::EndDisabled();
    }

    ImGui::SameLine();
    ImGui::Text("Shadow Status: %s", m_shadowClodTelemetry.status.c_str());

    if (!shadowVirtualShadowStatsResource || !shadowVirtualShadowFrameResource) {
        ImGui::TextDisabled("VSM stats unavailable: required stats/frame resources not found.");
    }

    if (!canCaptureVirtualShadow) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Capture Virtual Shadow Metrics")) {
        m_shadowVirtualShadowTelemetry.capturePending = true;
        m_shadowVirtualShadowTelemetry.captureHasPendingStats = false;
        m_shadowVirtualShadowTelemetry.captureHasPendingFrame = false;
        m_shadowVirtualShadowTelemetry.captureId++;
        m_shadowVirtualShadowTelemetry.status = "Capture requested.";

        const uint64_t captureId = m_shadowVirtualShadowTelemetry.captureId;

        readbackService->RequestGraphResourceCapture(
            "Vsm::ClearDirtyBitsPass",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::VirtualShadowStats),
            org::RangeSpec{},
            [this, captureId](br::ReadbackCaptureResult&& result) {
                if (!m_shadowVirtualShadowTelemetry.capturePending || m_shadowVirtualShadowTelemetry.captureId != captureId) {
                    return;
                }

                if (result.data.size() < sizeof(org::vsm::VsmStats)) {
                    m_shadowVirtualShadowTelemetry.capturePending = false;
                    m_shadowVirtualShadowTelemetry.status = "Capture failed: VSM stats payload too small.";
                    return;
                }

                std::memcpy(&m_shadowVirtualShadowTelemetry.stats, result.data.data(), sizeof(org::vsm::VsmStats));
                m_shadowVirtualShadowTelemetry.captureHasPendingStats = true;
                TryFinalizeCLodVirtualShadowCapture(captureId);
            });

        readbackService->RequestGraphResourceCapture(
            "Vsm::SetupPass",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::VirtualShadowFrame),
            org::RangeSpec{},
            [this, captureId](br::ReadbackCaptureResult&& result) {
                if (!m_shadowVirtualShadowTelemetry.capturePending || m_shadowVirtualShadowTelemetry.captureId != captureId) {
                    return;
                }

                if (result.data.size() < sizeof(org::vsm::VsmFrameInfo)) {
                    m_shadowVirtualShadowTelemetry.capturePending = false;
                    m_shadowVirtualShadowTelemetry.status = "Capture failed: VSM frame payload too small.";
                    return;
                }

                std::memcpy(&m_shadowVirtualShadowTelemetry.frame, result.data.data(), sizeof(org::vsm::VsmFrameInfo));
                m_shadowVirtualShadowTelemetry.captureHasPendingFrame = true;
                TryFinalizeCLodVirtualShadowCapture(captureId);
            });
    }
    if (!canCaptureVirtualShadow) {
        ImGui::EndDisabled();
    }

    ImGui::SameLine();
    ImGui::Text("VSM Status: %s", m_shadowVirtualShadowTelemetry.status.c_str());

    if (!reyesCaptureResourcesReady) {
        ImGui::TextDisabled("Reyes metrics unavailable: phase telemetry resources not found.");
    }

    if (!canCaptureReyes) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Capture Reyes Metrics")) {
        m_clodReyesTelemetryCapturePending = true;
        m_clodReyesTelemetryCaptureId++;
        m_clodReyesTelemetryHasPendingPhase1 = false;
        m_clodReyesTelemetryHasPendingPhase2 = false;
        m_clodReyesTelemetryPendingPhase1 = {};
        m_clodReyesTelemetryPendingPhase2 = {};
        m_clodReyesTelemetryStatus = "Reyes capture requested.";

        const uint64_t captureId = m_clodReyesTelemetryCaptureId;
        readbackService->RequestGraphResourceCapture(
            "CLodOpaque::ReyesPatchRasterPass1",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::ReyesTelemetryPhase1),
            org::RangeSpec{},
            [this, captureId](br::ReadbackCaptureResult&& result) {
                if (!m_clodReyesTelemetryCapturePending || m_clodReyesTelemetryCaptureId != captureId) {
                    return;
                }

                if (result.data.size() < sizeof(org::clod::CLodReyesTelemetry)) {
                    m_clodReyesTelemetryStatus = "Reyes capture failed: phase 1 payload too small.";
                    m_clodReyesTelemetryCapturePending = false;
                    return;
                }

                std::memcpy(&m_clodReyesTelemetryPendingPhase1, result.data.data(), sizeof(org::clod::CLodReyesTelemetry));
                m_clodReyesTelemetryHasPendingPhase1 = true;
                TryFinalizeCLodReyesTelemetryCapture(captureId);
            });

        readbackService->RequestGraphResourceCapture(
            "CLodOpaque::ReyesPatchRasterPass2",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::ReyesTelemetryPhase2),
            org::RangeSpec{},
            [this, captureId](br::ReadbackCaptureResult&& result) {
                if (!m_clodReyesTelemetryCapturePending || m_clodReyesTelemetryCaptureId != captureId) {
                    return;
                }

                if (result.data.size() < sizeof(org::clod::CLodReyesTelemetry)) {
                    m_clodReyesTelemetryStatus = "Reyes capture failed: phase 2 payload too small.";
                    m_clodReyesTelemetryCapturePending = false;
                    return;
                }

                std::memcpy(&m_clodReyesTelemetryPendingPhase2, result.data.data(), sizeof(org::clod::CLodReyesTelemetry));
                m_clodReyesTelemetryHasPendingPhase2 = true;
                TryFinalizeCLodReyesTelemetryCapture(captureId);
            });
    }
    if (!canCaptureReyes) {
        ImGui::EndDisabled();
    }

    ImGui::SameLine();
    ImGui::Text("Reyes Status: %s", m_clodReyesTelemetryStatus.c_str());

    if (!shadowReyesCaptureResourcesReady) {
        ImGui::TextDisabled("Shadow Reyes metrics unavailable: phase telemetry resource not found.");
    }

    if (!canCaptureShadowReyes) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Capture Shadow Reyes Metrics")) {
        m_shadowClodReyesTelemetryCapturePending = true;
        m_shadowClodReyesTelemetryCaptureId++;
        m_shadowClodReyesTelemetryPhase1 = {};
        m_shadowClodReyesTelemetryStatus = "Shadow Reyes capture requested.";

        const uint64_t captureId = m_shadowClodReyesTelemetryCaptureId;
        readbackService->RequestGraphResourceCapture(
            "Vsm::ClearDirtyBitsPass",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::ReyesTelemetryPhase1),
            org::RangeSpec{},
            [this, captureId](br::ReadbackCaptureResult&& result) {
                if (!m_shadowClodReyesTelemetryCapturePending || m_shadowClodReyesTelemetryCaptureId != captureId) {
                    return;
                }

                if (result.data.size() < sizeof(org::clod::CLodReyesTelemetry)) {
                    m_shadowClodReyesTelemetryStatus = "Shadow Reyes capture failed: phase 1 payload too small.";
                    m_shadowClodReyesTelemetryCapturePending = false;
                    return;
                }

                std::memcpy(&m_shadowClodReyesTelemetryPhase1, result.data.data(), sizeof(org::clod::CLodReyesTelemetry));
                m_shadowClodReyesTelemetryHasData = true;
                m_shadowClodReyesTelemetryCapturePending = false;
                m_shadowClodReyesTelemetryCaptureCount++;
                m_shadowClodReyesTelemetryStatus = "Shadow Reyes capture completed.";

                spdlog::info(
                    "Shadow Reyes telemetry capture: phase1 input={} owned={} bypass={} totalDice={} splitDepth={} rasterizedPatches={} rasterizedMicros={}",
                    m_shadowClodReyesTelemetryPhase1.visibleClusterInputCount,
                    m_shadowClodReyesTelemetryPhase1.ownedClusterOutputCount,
                    m_shadowClodReyesTelemetryPhase1.fullClusterOutputCount,
                    m_shadowClodReyesTelemetryPhase1.immediateDiceQueueEntryCount + m_shadowClodReyesTelemetryPhase1.finalDiceQueueEntryCount,
                    m_shadowClodReyesTelemetryPhase1.deepestSplitLevelReached,
                    m_shadowClodReyesTelemetryPhase1.patchRasterizedPatchCount,
                    m_shadowClodReyesTelemetryPhase1.patchRasterizedMicroTriangleCount);
            });
    }
    if (!canCaptureShadowReyes) {
        ImGui::EndDisabled();
    }

    ImGui::SameLine();
    ImGui::Text("Shadow Reyes Status: %s", m_shadowClodReyesTelemetryStatus.c_str());

    if (!alphaCaptureResourcesReady) {
        ImGui::TextDisabled("Alpha deep-visibility metrics unavailable: required resources not found.");
    }

    if (!canCaptureAlpha) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Capture CLod Alpha Metrics")) {
        m_clodAlphaTelemetryCapturePending = true;
        m_clodAlphaTelemetryCaptureId++;
        m_clodAlphaTelemetryHasPendingNodeCount = false;
        m_clodAlphaTelemetryHasPendingOverflow = false;
        m_clodAlphaTelemetryHasPendingStats = false;
        m_clodAlphaTelemetryPendingNodeCount = 0;
        m_clodAlphaTelemetryPendingOverflow = 0;
        m_clodAlphaTelemetryPendingStats = {};
        m_clodAlphaTelemetryStatus = "Alpha capture requested.";

        const uint64_t captureId = m_clodAlphaTelemetryCaptureId;
        readbackService->RequestGraphResourceCapture(
            "CLodAlpha::DeepVisibilityResolvePass",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::AlphaBlend, org::clod::CLodDiagnosticBuffer::DeepVisibilityCounter),
            org::RangeSpec{},
            [this, captureId](br::ReadbackCaptureResult&& result) {
                if (!m_clodAlphaTelemetryCapturePending || m_clodAlphaTelemetryCaptureId != captureId) {
                    return;
                }

                if (result.data.size() < sizeof(uint32_t)) {
                    m_clodAlphaTelemetryStatus = "Alpha capture failed: node counter payload too small.";
                    m_clodAlphaTelemetryCapturePending = false;
                    return;
                }

                std::memcpy(&m_clodAlphaTelemetryPendingNodeCount, result.data.data(), sizeof(uint32_t));
                m_clodAlphaTelemetryHasPendingNodeCount = true;
                TryFinalizeCLodAlphaTelemetryCapture(captureId);
            });

        readbackService->RequestGraphResourceCapture(
            "CLodAlpha::DeepVisibilityResolvePass",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::AlphaBlend, org::clod::CLodDiagnosticBuffer::DeepVisibilityOverflowCounter),
            org::RangeSpec{},
            [this, captureId](br::ReadbackCaptureResult&& result) {
                if (!m_clodAlphaTelemetryCapturePending || m_clodAlphaTelemetryCaptureId != captureId) {
                    return;
                }

                if (result.data.size() < sizeof(uint32_t)) {
                    m_clodAlphaTelemetryStatus = "Alpha capture failed: overflow payload too small.";
                    m_clodAlphaTelemetryCapturePending = false;
                    return;
                }

                std::memcpy(&m_clodAlphaTelemetryPendingOverflow, result.data.data(), sizeof(uint32_t));
                m_clodAlphaTelemetryHasPendingOverflow = true;
                TryFinalizeCLodAlphaTelemetryCapture(captureId);
            });

        readbackService->RequestGraphResourceCapture(
            "CLodAlpha::DeepVisibilityResolvePass",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::AlphaBlend, org::clod::CLodDiagnosticBuffer::DeepVisibilityStats),
            org::RangeSpec{},
            [this, captureId](br::ReadbackCaptureResult&& result) {
                if (!m_clodAlphaTelemetryCapturePending || m_clodAlphaTelemetryCaptureId != captureId) {
                    return;
                }

                if (result.data.size() < sizeof(org::clod::CLodDeepVisibilityStats)) {
                    m_clodAlphaTelemetryStatus = "Alpha capture failed: stats payload too small.";
                    m_clodAlphaTelemetryCapturePending = false;
                    return;
                }

                std::memcpy(&m_clodAlphaTelemetryPendingStats, result.data.data(), sizeof(org::clod::CLodDeepVisibilityStats));
                m_clodAlphaTelemetryHasPendingStats = true;
                TryFinalizeCLodAlphaTelemetryCapture(captureId);
            });
    }
    if (!canCaptureAlpha) {
        ImGui::EndDisabled();
    }

    ImGui::SameLine();
    ImGui::Text("Alpha Status: %s", m_clodAlphaTelemetryStatus.c_str());

    {
        org::clod::CLodStreamingOperationStats latestOps{};
        if (org::clod::TryReadCLodStreamingOperationStats(m_clodStreamingOpsLastSequence, latestOps)) {
            m_clodStreamingOpsLatest = latestOps;
            m_clodStreamingOpsHistory.push_back({ std::chrono::steady_clock::now(), latestOps });
        }

        org::clod::CLodDirectionalShadowDebugSnapshot latestShadowDebug{};
        if (org::clod::TryReadCLodDirectionalShadowDebugSnapshot(m_directionalShadowDebugLastSequence, latestShadowDebug)) {
            m_directionalShadowDebugLatest = latestShadowDebug;
        }

        const auto now = std::chrono::steady_clock::now();
        const auto horizon = std::chrono::seconds(5);
        m_clodStreamingOpsHistory.erase(
            std::remove_if(
                m_clodStreamingOpsHistory.begin(),
                m_clodStreamingOpsHistory.end(),
                [&](const CLodStreamingOpsHistorySample& sample) {
                    return (now - sample.timestamp) > horizon;
                }),
            m_clodStreamingOpsHistory.end());

        org::clod::CLodStreamingOperationStats max5s{};
        for (const auto& sample : m_clodStreamingOpsHistory) {
            max5s.loadRequested = std::max(max5s.loadRequested, sample.stats.loadRequested);
            max5s.loadUnique = std::max(max5s.loadUnique, sample.stats.loadUnique);
            max5s.loadApplied = std::max(max5s.loadApplied, sample.stats.loadApplied);
            max5s.loadFailed = std::max(max5s.loadFailed, sample.stats.loadFailed);
            max5s.decodedRequests = std::max(max5s.decodedRequests, sample.stats.decodedRequests);
            max5s.queuedLoadRequests = std::max(max5s.queuedLoadRequests, sample.stats.queuedLoadRequests);
            max5s.duplicateRequests = std::max(max5s.duplicateRequests, sample.stats.duplicateRequests);

            max5s.unloadRequested = std::max(max5s.unloadRequested, sample.stats.unloadRequested);
            max5s.unloadUnique = std::max(max5s.unloadUnique, sample.stats.unloadUnique);
            max5s.unloadApplied = std::max(max5s.unloadApplied, sample.stats.unloadApplied);
            max5s.unloadFailed = std::max(max5s.unloadFailed, sample.stats.unloadFailed);

            max5s.pendingCpuRequests = std::max(max5s.pendingCpuRequests, sample.stats.pendingCpuRequests);
            max5s.waitingForPagesRequests = std::max(max5s.waitingForPagesRequests, sample.stats.waitingForPagesRequests);
            max5s.inProgressRequests = std::max(max5s.inProgressRequests, sample.stats.inProgressRequests);
            max5s.diskIoRequests = std::max(max5s.diskIoRequests, sample.stats.diskIoRequests);
            max5s.pendingCommitGroups = std::max(max5s.pendingCommitGroups, sample.stats.pendingCommitGroups);
            max5s.readyCompletions = std::max(max5s.readyCompletions, sample.stats.readyCompletions);
            max5s.preallocationDeferrals = std::max(max5s.preallocationDeferrals, sample.stats.preallocationDeferrals);
            max5s.promotionDeferrals = std::max(max5s.promotionDeferrals, sample.stats.promotionDeferrals);
            max5s.completionSuccess = std::max(max5s.completionSuccess, sample.stats.completionSuccess);
            max5s.completionFailed = std::max(max5s.completionFailed, sample.stats.completionFailed);
            max5s.uploadQueuedGroups = std::max(max5s.uploadQueuedGroups, sample.stats.uploadQueuedGroups);
            max5s.residentGroups = std::max(max5s.residentGroups, sample.stats.residentGroups);
            max5s.residentAllocations = std::max(max5s.residentAllocations, sample.stats.residentAllocations);
            max5s.queuedRequests = std::max(max5s.queuedRequests, sample.stats.queuedRequests);
            max5s.completedResults = std::max(max5s.completedResults, sample.stats.completedResults);
            max5s.residentAllocationBytes = std::max(max5s.residentAllocationBytes, sample.stats.residentAllocationBytes);
            max5s.completedResultBytes = std::max(max5s.completedResultBytes, sample.stats.completedResultBytes);
            max5s.streamedBytesThisFrame = std::max(max5s.streamedBytesThisFrame, sample.stats.streamedBytesThisFrame);
            max5s.uploadQueuedBytes = std::max(max5s.uploadQueuedBytes, sample.stats.uploadQueuedBytes);
            max5s.requestToUploadSamples = std::max(max5s.requestToUploadSamples, sample.stats.requestToUploadSamples);
            max5s.requestToUploadAvgTicks = std::max(max5s.requestToUploadAvgTicks, sample.stats.requestToUploadAvgTicks);
            max5s.requestToUploadWorstTicks = std::max(max5s.requestToUploadWorstTicks, sample.stats.requestToUploadWorstTicks);
            max5s.requestToUploadWorstGroup = sample.stats.requestToUploadWorstTicks >= max5s.requestToUploadWorstTicks
                ? sample.stats.requestToUploadWorstGroup
                : max5s.requestToUploadWorstGroup;
            max5s.requestToResidentSamples = std::max(max5s.requestToResidentSamples, sample.stats.requestToResidentSamples);
            max5s.requestToResidentAvgTicks = std::max(max5s.requestToResidentAvgTicks, sample.stats.requestToResidentAvgTicks);
            max5s.requestToResidentWorstTicks = std::max(max5s.requestToResidentWorstTicks, sample.stats.requestToResidentWorstTicks);
            max5s.requestToResidentWorstGroup = sample.stats.requestToResidentWorstTicks >= max5s.requestToResidentWorstTicks
                ? sample.stats.requestToResidentWorstGroup
                : max5s.requestToResidentWorstGroup;
            max5s.diskQueueToCompleteAvgTicks = std::max(max5s.diskQueueToCompleteAvgTicks, sample.stats.diskQueueToCompleteAvgTicks);
            max5s.diskQueueToCompleteWorstTicks = std::max(max5s.diskQueueToCompleteWorstTicks, sample.stats.diskQueueToCompleteWorstTicks);
            max5s.uploadToResidentAvgTicks = std::max(max5s.uploadToResidentAvgTicks, sample.stats.uploadToResidentAvgTicks);
            max5s.uploadToResidentWorstTicks = std::max(max5s.uploadToResidentWorstTicks, sample.stats.uploadToResidentWorstTicks);
            max5s.commitToResidentAvgTicks = std::max(max5s.commitToResidentAvgTicks, sample.stats.commitToResidentAvgTicks);
            max5s.commitToResidentWorstTicks = std::max(max5s.commitToResidentWorstTicks, sample.stats.commitToResidentWorstTicks);
            max5s.pendingCpuMaxAgeTicks = std::max(max5s.pendingCpuMaxAgeTicks, sample.stats.pendingCpuMaxAgeTicks);
            max5s.pendingCpuMaxAgeGroup = sample.stats.pendingCpuMaxAgeTicks >= max5s.pendingCpuMaxAgeTicks
                ? sample.stats.pendingCpuMaxAgeGroup
                : max5s.pendingCpuMaxAgeGroup;
            max5s.diskIoMaxAgeTicks = std::max(max5s.diskIoMaxAgeTicks, sample.stats.diskIoMaxAgeTicks);
            max5s.diskIoMaxAgeGroup = sample.stats.diskIoMaxAgeTicks >= max5s.diskIoMaxAgeTicks
                ? sample.stats.diskIoMaxAgeGroup
                : max5s.diskIoMaxAgeGroup;
            max5s.pendingCommitMaxAgeTicks = std::max(max5s.pendingCommitMaxAgeTicks, sample.stats.pendingCommitMaxAgeTicks);
            max5s.pendingCommitMaxAgeGroup = sample.stats.pendingCommitMaxAgeTicks >= max5s.pendingCommitMaxAgeTicks
                ? sample.stats.pendingCommitMaxAgeGroup
                : max5s.pendingCommitMaxAgeGroup;
        }

        auto formatBytes = [](uint64_t bytes) {
            const double kib = 1024.0;
            const double mib = kib * 1024.0;
            const double gib = mib * 1024.0;

            if (bytes >= static_cast<uint64_t>(gib)) {
                return std::format("{:.2f} GiB", static_cast<double>(bytes) / gib);
            }
            if (bytes >= static_cast<uint64_t>(mib)) {
                return std::format("{:.2f} MiB", static_cast<double>(bytes) / mib);
            }
            if (bytes >= static_cast<uint64_t>(kib)) {
                return std::format("{:.2f} KiB", static_cast<double>(bytes) / kib);
            }

            return std::format("{} B", bytes);
        };

        ImGui::Separator();
        ImGui::TextUnformatted("Streaming operations (per frame)");
        ImGui::Text("Load: requested=%u unique=%u applied=%u failed=%u",
            m_clodStreamingOpsLatest.loadRequested,
            m_clodStreamingOpsLatest.loadUnique,
            m_clodStreamingOpsLatest.loadApplied,
            m_clodStreamingOpsLatest.loadFailed);
        ImGui::Text("Feedback: decoded=%u queued=%u duplicates=%u",
            m_clodStreamingOpsLatest.decodedRequests,
            m_clodStreamingOpsLatest.queuedLoadRequests,
            m_clodStreamingOpsLatest.duplicateRequests);
        ImGui::Text("Unload: requested=%u unique=%u applied=%u failed=%u",
            m_clodStreamingOpsLatest.unloadRequested,
            m_clodStreamingOpsLatest.unloadUnique,
            m_clodStreamingOpsLatest.unloadApplied,
            m_clodStreamingOpsLatest.unloadFailed);
        ImGui::Text("CPU backlog: pending=%u waitingPages=%u inProgress=%u diskIo=%u readyCompletions=%u commitPending=%u",
            m_clodStreamingOpsLatest.pendingCpuRequests,
            m_clodStreamingOpsLatest.waitingForPagesRequests,
            m_clodStreamingOpsLatest.inProgressRequests,
            m_clodStreamingOpsLatest.diskIoRequests,
            m_clodStreamingOpsLatest.readyCompletions,
            m_clodStreamingOpsLatest.pendingCommitGroups);
        ImGui::Text("Deferrals: prealloc=%u promotion=%u completions ok=%u failed=%u",
            m_clodStreamingOpsLatest.preallocationDeferrals,
            m_clodStreamingOpsLatest.promotionDeferrals,
            m_clodStreamingOpsLatest.completionSuccess,
            m_clodStreamingOpsLatest.completionFailed);
        ImGui::Text("Resident: groups=%u allocations=%u bytes=%s",
            m_clodStreamingOpsLatest.residentGroups,
            m_clodStreamingOpsLatest.residentAllocations,
            formatBytes(m_clodStreamingOpsLatest.residentAllocationBytes).c_str());
        ImGui::Text("Backlog: queued=%u completed=%u completedBytes=%s",
            m_clodStreamingOpsLatest.queuedRequests,
            m_clodStreamingOpsLatest.completedResults,
            formatBytes(m_clodStreamingOpsLatest.completedResultBytes).c_str());
        {
            const double kbPerFrame = static_cast<double>(m_clodStreamingOpsLatest.streamedBytesThisFrame) / 1024.0;
            const float fps = ImGui::GetIO().Framerate;
            const double gbPerSec = (fps > 0.0f)
                ? (static_cast<double>(m_clodStreamingOpsLatest.streamedBytesThisFrame) * static_cast<double>(fps)) / (1024.0 * 1024.0 * 1024.0)
                : 0.0;
            ImGui::Text("Throughput: %.1f KB/frame  %.3f GB/s uploadQueued=%s groups=%u",
                kbPerFrame,
                gbPerSec,
                formatBytes(m_clodStreamingOpsLatest.uploadQueuedBytes).c_str(),
                m_clodStreamingOpsLatest.uploadQueuedGroups);
        }
        ImGui::Text("Latency ticks: req->upload avg=%u worst=%u group=%u samples=%u",
            m_clodStreamingOpsLatest.requestToUploadAvgTicks,
            m_clodStreamingOpsLatest.requestToUploadWorstTicks,
            m_clodStreamingOpsLatest.requestToUploadWorstGroup,
            m_clodStreamingOpsLatest.requestToUploadSamples);
        ImGui::Text("Latency ticks: req->resident avg=%u worst=%u group=%u samples=%u",
            m_clodStreamingOpsLatest.requestToResidentAvgTicks,
            m_clodStreamingOpsLatest.requestToResidentWorstTicks,
            m_clodStreamingOpsLatest.requestToResidentWorstGroup,
            m_clodStreamingOpsLatest.requestToResidentSamples);
        ImGui::Text("Stage ticks: disk avg=%u worst=%u upload->resident avg=%u worst=%u commit->resident avg=%u worst=%u",
            m_clodStreamingOpsLatest.diskQueueToCompleteAvgTicks,
            m_clodStreamingOpsLatest.diskQueueToCompleteWorstTicks,
            m_clodStreamingOpsLatest.uploadToResidentAvgTicks,
            m_clodStreamingOpsLatest.uploadToResidentWorstTicks,
            m_clodStreamingOpsLatest.commitToResidentAvgTicks,
            m_clodStreamingOpsLatest.commitToResidentWorstTicks);
        ImGui::Text("Oldest active: pendingCpu=%u group=%u diskIo=%u group=%u commit=%u group=%u",
            m_clodStreamingOpsLatest.pendingCpuMaxAgeTicks,
            m_clodStreamingOpsLatest.pendingCpuMaxAgeGroup,
            m_clodStreamingOpsLatest.diskIoMaxAgeTicks,
            m_clodStreamingOpsLatest.diskIoMaxAgeGroup,
            m_clodStreamingOpsLatest.pendingCommitMaxAgeTicks,
            m_clodStreamingOpsLatest.pendingCommitMaxAgeGroup);

        ImGui::TextUnformatted("Max in last 5 seconds");
        ImGui::Text("Load max: requested=%u unique=%u applied=%u failed=%u",
            max5s.loadRequested,
            max5s.loadUnique,
            max5s.loadApplied,
            max5s.loadFailed);
        ImGui::Text("Feedback max: decoded=%u queued=%u duplicates=%u",
            max5s.decodedRequests,
            max5s.queuedLoadRequests,
            max5s.duplicateRequests);
        ImGui::Text("Unload max: requested=%u unique=%u applied=%u failed=%u",
            max5s.unloadRequested,
            max5s.unloadUnique,
            max5s.unloadApplied,
            max5s.unloadFailed);
        ImGui::Text("CPU backlog max: pending=%u waitingPages=%u inProgress=%u diskIo=%u readyCompletions=%u commitPending=%u",
            max5s.pendingCpuRequests,
            max5s.waitingForPagesRequests,
            max5s.inProgressRequests,
            max5s.diskIoRequests,
            max5s.readyCompletions,
            max5s.pendingCommitGroups);
        ImGui::Text("Deferrals max: prealloc=%u promotion=%u completions ok=%u failed=%u",
            max5s.preallocationDeferrals,
            max5s.promotionDeferrals,
            max5s.completionSuccess,
            max5s.completionFailed);
        ImGui::Text("Resident max: groups=%u allocations=%u bytes=%s",
            max5s.residentGroups,
            max5s.residentAllocations,
            formatBytes(max5s.residentAllocationBytes).c_str());
        ImGui::Text("Backlog max: queued=%u completed=%u completedBytes=%s",
            max5s.queuedRequests,
            max5s.completedResults,
            formatBytes(max5s.completedResultBytes).c_str());
        {
            const double kbPerFrame = static_cast<double>(max5s.streamedBytesThisFrame) / 1024.0;
            const float fps = ImGui::GetIO().Framerate;
            const double gbPerSec = (fps > 0.0f)
                ? (static_cast<double>(max5s.streamedBytesThisFrame) * static_cast<double>(fps)) / (1024.0 * 1024.0 * 1024.0)
                : 0.0;
            ImGui::Text("Throughput max: %.1f KB/frame  %.3f GB/s uploadQueued=%s groups=%u",
                kbPerFrame,
                gbPerSec,
                formatBytes(max5s.uploadQueuedBytes).c_str(),
                max5s.uploadQueuedGroups);
        }
        ImGui::Text("Latency max ticks: req->upload avg=%u worst=%u group=%u samples=%u",
            max5s.requestToUploadAvgTicks,
            max5s.requestToUploadWorstTicks,
            max5s.requestToUploadWorstGroup,
            max5s.requestToUploadSamples);
        ImGui::Text("Latency max ticks: req->resident avg=%u worst=%u group=%u samples=%u",
            max5s.requestToResidentAvgTicks,
            max5s.requestToResidentWorstTicks,
            max5s.requestToResidentWorstGroup,
            max5s.requestToResidentSamples);
        ImGui::Text("Stage max ticks: disk avg=%u worst=%u upload->resident avg=%u worst=%u commit->resident avg=%u worst=%u",
            max5s.diskQueueToCompleteAvgTicks,
            max5s.diskQueueToCompleteWorstTicks,
            max5s.uploadToResidentAvgTicks,
            max5s.uploadToResidentWorstTicks,
            max5s.commitToResidentAvgTicks,
            max5s.commitToResidentWorstTicks);
        ImGui::Text("Oldest active max: pendingCpu=%u group=%u diskIo=%u group=%u commit=%u group=%u",
            max5s.pendingCpuMaxAgeTicks,
            max5s.pendingCpuMaxAgeGroup,
            max5s.diskIoMaxAgeTicks,
            max5s.diskIoMaxAgeGroup,
            max5s.pendingCommitMaxAgeTicks,
            max5s.pendingCommitMaxAgeGroup);
    }

    const auto drawWorkGraphCaptureSection = [&](const char* title, const CLodWorkGraphCaptureState& captureState) {
        ImGui::Separator();
        ImGui::TextUnformatted(title);

        if (captureState.capturePending) {
            ImGui::Text("Telemetry capture status: pending...");
        }
        else if (!captureState.hasData) {
            ImGui::TextDisabled("No telemetry capture results yet.");
        }
        else {
            auto counter = [&](org::clod::CLodWorkGraphCounterIndex idx) -> uint32_t {
                return captureState.counters.counters[static_cast<size_t>(idx)];
            };

            auto drawUtilizationRow = [&](const char* label, uint32_t active, uint32_t total) {
                const float efficiency = (total > 0)
                    ? (100.0f * static_cast<float>(active) / static_cast<float>(total))
                    : 0.0f;
                ImGui::Text("%s: %u / %u (%.1f%%)", label, active, total, efficiency);
            };

            ImGui::Text("Telemetry captures: %llu", static_cast<unsigned long long>(captureState.captureCount));
            const uint32_t sourceGroupMismatchCount = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderSourceGroupMismatch);
            if (sourceGroupMismatchCount != 0u) {
                ImGui::TextColored(
                    ImVec4(1.0f, 0.15f, 0.10f, 1.0f),
                    "Source group mismatches: %u",
                    sourceGroupMismatchCount);
            }
            else {
                ImGui::Text("Source group mismatches: %u", sourceGroupMismatchCount);
            }
            const uint32_t zeroPageSlabCount = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailedZeroPageSlab);
            if (zeroPageSlabCount != 0u) {
                ImGui::TextColored(
                    ImVec4(1.0f, 0.15f, 0.10f, 1.0f),
                    "Zero page slab: %u",
                    zeroPageSlabCount);
            }
            else {
                ImGui::Text("Zero page slab: %u", zeroPageSlabCount);
            }
            drawUtilizationRow(
                "ObjectCull active draw threads",
                counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullInRangeThreads),
                counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullThreads));
            drawUtilizationRow(
                "ObjectCull visible threads",
                counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullVisibleThreads),
                counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullInRangeThreads));

            const uint32_t objectCullRejectedFrustum = counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullRejectedFrustum);
            const uint32_t objectCullInvalidBounds = counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullInvalidBounds);
            const uint32_t objectCullRejectedTotal = objectCullRejectedFrustum + objectCullInvalidBounds;
            ImGui::Text("ObjectCull rejected: %u", objectCullRejectedTotal);
            if (objectCullRejectedTotal > 0u) {
                auto rejectionRow = [](const char* label, uint32_t count, uint32_t total) {
                    const float pct = (total > 0)
                        ? (100.0f * static_cast<float>(count) / static_cast<float>(total))
                        : 0.0f;
                    ImGui::Text("  %s: %u (%.1f%%)", label, count, pct);
                };
                rejectionRow("Invalid bounds", objectCullInvalidBounds, objectCullRejectedTotal);
                rejectionRow("Frustum reject", objectCullRejectedFrustum, objectCullRejectedTotal);
            }
            drawUtilizationRow(
                "TraverseNodes active child threads",
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesActiveChildThreads),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesThreads));
            drawUtilizationRow(
                "ClusterCull in-range threads",
                counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullInRangeThreads),
                counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullThreads));

            const uint32_t bucketDispatchRecords = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullBucketRecordsDispatched);
            const uint32_t phase2Records = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullDenseExpansionBuckets);
            const uint32_t denseClustersDispatched = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullDenseClustersDispatched);
            const bool denseDispatchActive = (phase2Records > 0u || denseClustersDispatched > 0u);
            const char* clusterDispatchMode = denseDispatchActive
                ? ((bucketDispatchRecords > 0u) ? "mixed" : "phase2 records")
                : "bucketed";
            ImGui::Text(
                "ClusterCull dispatch mode: %s | bucket records=%u | phase2 records=%u | phase2 clusters=%u",
                clusterDispatchMode,
                bucketDispatchRecords,
                phase2Records,
                denseClustersDispatched);

            const uint32_t clusterActiveLanes = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullActiveLanes);
            const uint32_t clusterSurvivingLanes = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullSurvivingLanes);
            drawUtilizationRow("ClusterCull surviving lanes", clusterSurvivingLanes, clusterActiveLanes);

            ImGui::Text("Traverse node records: internal=%u leaf=%u culled=%u rejectedByError=%u",
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesInternalNodeRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesLeafNodeRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCulledNodeRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesRejectedByErrorRecords));
			ImGui::Text("Animated node bounds: explicit=%u explicitFrustumReject=%u overflowFallback=%u assemblyFallback=%u invalidFallback=%u",
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitEvaluations),
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitFrustumRejected),
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsOverflowFallbacks),
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsAssemblyFallbacks),
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsInvalidFallbacks));

            ImGui::Text("Voxel leaves: reached=%u rejectedByError=%u segmentPageHit=%u segmentPageMiss=%u rasterWork=%u rasterDrop=%u",
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelLeafRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRejectedByErrorRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelSegmentPageHits),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelSegmentPageMisses),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRasterWorkRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRasterWorkDropped));

            const uint32_t traverseCoalescedLaunches = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedLaunches);
            const uint32_t traverseCoalescedInputRecords = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedInputRecords);
            const float avgRecordsPerLaunch = (traverseCoalescedLaunches > 0)
                ? (static_cast<float>(traverseCoalescedInputRecords) / static_cast<float>(traverseCoalescedLaunches))
                : 0.0f;
            const float packingPercent = 100.0f * avgRecordsPerLaunch / 8.0f;

            ImGui::Text("Traverse coalesced launches: %u | input records: %u | avg records/launch: %.2f (%.1f%% of 8)",
                traverseCoalescedLaunches,
                traverseCoalescedInputRecords,
                avgRecordsPerLaunch,
                packingPercent);

            std::array<uint32_t, 8> traverseInputHistogram = {
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedInputCount1),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedInputCount2),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedInputCount3),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedInputCount4),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedInputCount5),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedInputCount6),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedInputCount7),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCoalescedInputCount8)
            };

            ImGui::TextUnformatted("Traverse coalesced input histogram (records per launch):");
            float histogramValues[8] = {};
            for (size_t i = 0; i < traverseInputHistogram.size(); ++i) {
                histogramValues[i] = static_cast<float>(traverseInputHistogram[i]);
            }

            static const char* kHistogramLabels[8] = { "1", "2", "3", "4", "5", "6", "7", "8" };
            const std::string histogramId = std::string("##TraverseCoalescedInputHistogram") + title;
            if (ImPlot::BeginPlot(histogramId.c_str(), ImVec2(-1.0f, 150.0f), ImPlotFlags_NoLegend)) {
                ImPlot::SetupAxes("Records", "Launches", ImPlotAxisFlags_AutoFit, ImPlotAxisFlags_AutoFit);
                ImPlot::SetupAxisTicks(ImAxis_X1, 0.0, 7.0, 8, kHistogramLabels);
                ImPlot::PlotBars("Launches", histogramValues, 8, 0.6f, 0.0f);
                ImPlot::EndPlot();
            }

            const uint32_t clusterWaves = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullWaves);
            const uint32_t zeroSurvivorWaves = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullZeroSurvivorWaves);
            const uint32_t survivingWaves = (clusterWaves > zeroSurvivorWaves)
                ? (clusterWaves - zeroSurvivorWaves)
                : 0u;
            drawUtilizationRow("ClusterCull waves with survivors", survivingWaves, clusterWaves);

            ImGui::Text("Visible cluster writes: %u", counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullVisibleClusterWrites));

            ImGui::Separator();
            ImGui::TextUnformatted("Raster bucket sort/compaction");
            {
                const uint32_t histInputs = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramInputs);
                const uint32_t histVoxels = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramVoxelSkipped);
                const uint32_t histReyes = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramReyesSkipped);
                const uint32_t histTriangles = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramTriangleContributors);
                const uint32_t compactInputs = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionInputs);
                const uint32_t compactVoxels = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionVoxelSkipped);
                const uint32_t compactReyes = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionReyesSkipped);
                const uint32_t compactTriangles = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionTriangleEmitted);
                const uint32_t rasterGroups = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderGroups);
                const uint32_t rasterInRange = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInRange);
                const uint32_t rasterInitFailed = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailed);
                const uint32_t rasterOutputTriangles = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderOutputTriangles);
                const uint32_t rasterZeroTriangleOutputs = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderZeroTriangleOutputs);
                const uint32_t rasterInitZeroPage = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailedZeroPageSlab);
                const uint32_t rasterInitMeshletOob = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailedMeshletOutOfBounds);
                const uint32_t rasterInitInvalidOutput = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailedInvalidOutputCounts);
                const uint32_t rasterSourceGroupMismatch = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderSourceGroupMismatch);
                const uint32_t pixelInvocations = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelShaderInvocations);
                const uint32_t pixelScissorRejected = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelScissorRejected);
                const uint32_t pixelBoundsRejected = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelTargetBoundsRejected);
                const uint32_t pixelVisibilityWrites = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVisibilityWrites);
                const uint32_t pixelVsmClipmapRejected = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVirtualShadowClipmapRejected);
                const uint32_t pixelVsmPageRejected = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVirtualShadowPageRejected);
                const uint32_t pixelVsmWrites = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVirtualShadowWrites);
                ImGui::Text("Histogram: input=%u triangles=%u voxelsSkipped=%u reyesSkipped=%u",
                    histInputs,
                    histTriangles,
                    histVoxels,
                    histReyes);
                ImGui::Text("Compaction: input=%u emittedTriangles=%u voxelsSkipped=%u reyesSkipped=%u",
                    compactInputs,
                    compactTriangles,
                    compactVoxels,
                    compactReyes);
                ImGui::Text("Raster MS: groups=%u inRange=%u initFailed=%u outputTriangles=%u zeroTriOutputs=%u",
                    rasterGroups,
                    rasterInRange,
                    rasterInitFailed,
                    rasterOutputTriangles,
                    rasterZeroTriangleOutputs);
                ImGui::Text("Raster MS init failures: zeroPageSlab=%u meshletOOB=%u invalidOutputCounts=%u",
                    rasterInitZeroPage,
                    rasterInitMeshletOob,
                    rasterInitInvalidOutput);
                ImGui::Text("Raster MS diagnostics: sourceGroupMismatch=%u", rasterSourceGroupMismatch);
                ImGui::Text("Raster PS: invocations=%u scissorRejected=%u boundsRejected=%u visibilityWrites=%u",
                    pixelInvocations,
                    pixelScissorRejected,
                    pixelBoundsRejected,
                    pixelVisibilityWrites);
                ImGui::Text("Raster PS VSM: clipmapRejected=%u pageRejected=%u writes=%u",
                    pixelVsmClipmapRejected,
                    pixelVsmPageRejected,
                    pixelVsmWrites);
            }

            ImGui::Separator();
            ImGui::TextUnformatted("ClusterCull meshlet rejection breakdown");
            {
                const uint32_t rejFrustum = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedFrustum);
                const uint32_t rejCond2 = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedCondition2);
                const uint32_t rejOccl = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedOcclusion);
                const uint32_t rejOOR = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedOutOfRange);
                const uint32_t rejPageBounds = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedPageBounds);
                const uint32_t rejCleanPages = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedCleanPages);
                const uint32_t shadowClipmapMisses = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullShadowClipmapMisses);
                const uint32_t shadowDirtyRegionHits = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullShadowDirtyRegionHits);
                const uint32_t shadowDirtyQueries = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullShadowDirtyQueries);
                const uint32_t shadowDirtyClipped = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullShadowDirtyQueriesClipped);
                const uint32_t shadowDirtyCoarseMipChecks = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullShadowDirtyRegionCoarseMipChecks);
                const uint32_t survived = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullSurvivingLanes);
                const uint32_t totalRejected = rejFrustum + rejCond2 + rejOccl + rejOOR + rejPageBounds + rejCleanPages;

                ImGui::Text("Survived: %u", survived);
                ImGui::Text("Rejected total: %u", totalRejected);

                auto rejectionRow = [](const char* label, uint32_t count, uint32_t total) {
                    const float pct = (total > 0)
                        ? (100.0f * static_cast<float>(count) / static_cast<float>(total))
                        : 0.0f;
                    ImGui::Text("  %s: %u (%.1f%%)", label, count, pct);
                };
                rejectionRow("Frustum cull", rejFrustum, totalRejected);
                rejectionRow("Condition 2 (child group refinement)", rejCond2, totalRejected);
                rejectionRow("Occlusion cull", rejOccl, totalRejected);
                rejectionRow(
                    denseDispatchActive ? "Inactive iterations / tail lanes" : "WaveActiveMax padding (inactive iterations)",
                    rejOOR,
                    totalRejected);
                rejectionRow("Page bounds overflow", rejPageBounds, totalRejected);
                rejectionRow("Clean shadow pages", rejCleanPages, totalRejected);
                ImGui::Text("  Shadow clipmap misses: %u", shadowClipmapMisses);
                ImGui::Text("  Shadow dirty queries: %u | clipped: %u | coarse-mip checks: %u",
                    shadowDirtyQueries,
                    shadowDirtyClipped,
                    shadowDirtyCoarseMipChecks);
                ImGui::Text("  Shadow dirty hits: %u | clean-page rejects: %u",
                    shadowDirtyRegionHits,
                    rejCleanPages);
            }

            ImGui::Separator();
            ImGui::TextUnformatted("SW/HW classification breakdown");
            {
                const uint32_t contributing = counter(org::clod::CLodWorkGraphCounterIndex::ClassifyContributing);
                const uint32_t routedHW = counter(org::clod::CLodWorkGraphCounterIndex::ClassifyRoutedHW);
                const uint32_t routedSW = counter(org::clod::CLodWorkGraphCounterIndex::ClassifyRoutedSW);
                ImGui::Text("Contributing (survived cull): %u", contributing);
                ImGui::Text("Routed -> HW: %u | SW: %u", routedHW, routedSW);
                if (contributing > 0) {
                    ImGui::Text("  HW: %.1f%% | SW: %.1f%%",
                        100.0f * routedHW / (float)contributing,
                        100.0f * routedSW / (float)contributing);
                }
                ImGui::Text("  SW classification disabled (contributes but !swRasterEnabled): %u",
                    counter(org::clod::CLodWorkGraphCounterIndex::ClassifySwDisabled));
            }

            ImGui::Separator();
            ImGui::TextUnformatted("Occlusion -> Phase 2 enqueue attempts");
            ImGui::Text("Node attempts: %u | Cluster attempts: %u",
                counter(org::clod::CLodWorkGraphCounterIndex::Phase1OcclusionNodeReplayEnqueueAttempts),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase1OcclusionClusterReplayEnqueueAttempts));

            ImGui::TextUnformatted("Phase 2 replay launch validation");
            ImGui::Text("ReplayNode launches: %u | input records: %u",
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayNodeLaunches),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayNodeInputRecords));
            ImGui::Text("ReplayNode emitted traverse records: %u",
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayNodeRecordsEmitted));
            ImGui::Text("ReplayMeshlet launches: %u | input records: %u | emitted bucket records: %u",
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayMeshletLaunches),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayMeshletInputRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayMeshletBucketRecordsEmitted));

            ImGui::TextUnformatted("Phase 2 downstream consumption");
            ImGui::Text("Replay Traverse records consumed: %u",
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayTraverseRecordsConsumed));
            ImGui::Text("Replay ClusterCull bucket records consumed: %u",
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayClusterBucketRecordsConsumed));
        }

        ImGui::Separator();
        ImGui::TextUnformatted("Extended capture statistics");
        if (captureState.captureStatsPending) {
            ImGui::Text("Capture stats status: pending...");
        }
        else if (!captureState.captureStatsAvailable) {
            ImGui::TextDisabled("No extended capture results yet.");
        }
        else {
            ImGui::Text("Visible clusters: %u", captureState.captureStats.visibleClusterCount);
            ImGui::Text("Unique views: %u | Unique instances: %u | Unique meshlets: %u",
                captureState.captureStats.uniqueViews,
                captureState.captureStats.uniqueInstances,
                captureState.captureStats.uniqueMeshlets);
            ImGui::Text("Avg clusters/view: %.2f | Avg clusters/instance: %.2f",
                captureState.captureStats.avgClustersPerView,
                captureState.captureStats.avgClustersPerInstance);
            ImGui::Text("Max clusters/view: %u (%.1f%% of total)",
                captureState.captureStats.maxClustersPerView,
                captureState.captureStats.dominantViewPercent);
            ImGui::Text("Max clusters/instance: %u (%.1f%% of total)",
                captureState.captureStats.maxClustersPerInstance,
                captureState.captureStats.dominantInstancePercent);
        }
    };

    drawWorkGraphCaptureSection("Primary CLod WG", m_clodTelemetry);
    drawWorkGraphCaptureSection("Shadow CLod WG", m_shadowClodTelemetry);

    ImGui::Separator();
    ImGui::TextUnformatted("Directional shadow clipmap snapshot");
    ImGui::Text("Clipmaps published: %u", m_directionalShadowDebugLatest.clipmapCount);
    for (uint32_t clipmapIndex = 0; clipmapIndex < m_directionalShadowDebugLatest.clipmapCount; ++clipmapIndex) {
        const auto& clipmap = m_directionalShadowDebugLatest.clipmaps[clipmapIndex];
        if (clipmap.valid == 0u) {
            continue;
        }

        ImGui::Text(
            "Clip %u: pos=(%.2f, %.2f, %.2f) size=%.2f near=%.3f far=%.3f pageOffset=(%lld, %lld)",
            clipmapIndex,
            clipmap.positionWorldSpace[0],
            clipmap.positionWorldSpace[1],
            clipmap.positionWorldSpace[2],
            clipmap.clipDiameter,
            clipmap.nearPlane,
            clipmap.farPlane,
            static_cast<long long>(clipmap.pageOffsetX),
            static_cast<long long>(clipmap.pageOffsetY));
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Virtual Shadow Map");
    if (m_shadowVirtualShadowTelemetry.capturePending) {
        ImGui::Text("VSM capture status: pending...");
    }
    else if (!m_shadowVirtualShadowTelemetry.hasData) {
        ImGui::TextDisabled("No VSM capture results yet.");
    }
    else {
        const org::vsm::VsmStats& stats = m_shadowVirtualShadowTelemetry.stats;
        const org::vsm::VsmFrameInfo& frameInfo = m_shadowVirtualShadowTelemetry.frame;
        const uint32_t displayedClipmapCount = (std::min)(
            (std::max)((std::max)(stats.activeClipmapCount, stats.validClipmapCount), frameInfo.directionalClipmapCount),
            org::vsm::VsmMaxSupportedClipmapCount);
        ImGui::Text("Captures: %llu", static_cast<unsigned long long>(m_shadowVirtualShadowTelemetry.captureCount));
        ImGui::Text("Clipmaps: active=%u valid=%u supportedMax=%u", stats.activeClipmapCount, stats.validClipmapCount, org::vsm::VsmMaxSupportedClipmapCount);
        ImGui::Text(
            "Frame: index=%u publishedActive=%u virtualRes=%u pageTable=%u physicalAtlas=%ux%u maxPhysicalPages=%u maxRequests=%u lodBias=%.2f (applied %.2f)",
            frameInfo.frameIndex,
            frameInfo.directionalClipmapCount,
            frameInfo.virtualResolution,
            frameInfo.pageTableResolution,
            frameInfo.physicalAtlasPagesWide,
            frameInfo.physicalAtlasPagesHigh,
            frameInfo.maxPhysicalPages,
            frameInfo.maxAllocationRequests,
            frameInfo.directionalLodBias,
            stats.effectiveDirectionalLodBias);
        const uint32_t allocatablePhysicalPages = std::min(
            stats.freePhysicalPageCount + stats.reusablePhysicalPageCount,
            frameInfo.maxPhysicalPages);
        const uint32_t unbackedAllocationRequests =
            stats.allocationRequestCount > allocatablePhysicalPages
            ? stats.allocationRequestCount - allocatablePhysicalPages
            : 0u;
        ImGui::Text("Allocator: requests=%u dispatchGroups=%u freePages=%u reusablePages=%u allocatable=%u unbacked=%u",
            stats.allocationRequestCount,
            stats.allocationDispatchGroupCount,
            stats.freePhysicalPageCount,
            stats.reusablePhysicalPageCount,
            allocatablePhysicalPages,
            unbackedAllocationRequests);
        ImGui::Text(
            "Page budgets: total=%s%u upgrade=%s%u | admittedTotal=%u | normal eligible=%u admitted=%u deferred=%u | upgrade eligible=%u admitted=%u deferred=%u",
            stats.configuredPageRenderBudget == 0u ? "unlimited/" : "",
            stats.configuredPageRenderBudget,
            stats.configuredUpgradePageRenderBudget == 0u ? "unlimited/" : "",
            stats.configuredUpgradePageRenderBudget,
            stats.admittedPageCount,
            stats.normalEligiblePageCount,
            stats.normalAdmittedPageCount,
            stats.normalDeferredPageCount,
            stats.upgradeEligiblePageCount,
            stats.upgradeAdmittedPageCount,
            stats.upgradeDeferredPageCount);
        ImGui::Text(
            "Streaming upgrades: invalidDependencies=%u",
            stats.invalidUpgradeDependencyCount);
        ImGui::Text(
            "Rendered pages: normal=%u upgrade=%u | candidates input=%u",
            stats.normalRenderedPageCount,
            stats.upgradeRenderedPageCount,
            stats.upgradeCandidateInputCount);
        ImGui::Text(
            "Upgrade queues: raw=%u rawOverflow=%u ready=%u readyOverflow=%u",
            stats.upgradeRawPageCount,
            stats.upgradeRawPageOverflowCount,
            stats.readyUpgradePageCount,
            stats.readyUpgradePageOverflowCount);
        ImGui::Text(
            "Upgrade overflows (cumulative): candidateAppend=%u queue=%u",
            stats.cumulativeUpgradeCandidateAppendOverflowCount,
            stats.cumulativeUpgradeQueueOverflowCount);
        ImGui::Text(
            "Controller: sunLoad=%.1f%% targetBias=%.2f smoothedBias=%.2f recoveryStableFrames=%u",
            stats.currentAllocationPercentage * 100.0f,
            stats.targetPressureLodBias,
            stats.smoothedPressureLodBias,
            stats.framesSinceOverBudget);
        ImGui::Text("Lifecycle diagnostics: setupReset=%u requestOverflow=%u unwrittenClears=%u",
            stats.setupResetApplied,
            stats.markRequestOverflowCount,
            std::accumulate(
                std::begin(stats.clearedUnwrittenDirtyPages),
                std::end(stats.clearedUnwrittenDirtyPages),
                0u));
        ImGui::Text("Setup reset reasons: forced=%u noPrev=%u structureMismatch=%u lightDirChanged=%u",
            stats.setupResetForced,
            stats.setupResetNoPreviousState,
            stats.setupResetStructureMismatch,
            stats.setupResetLightDirectionChanged);
        uint32_t totalVisitedPageTableEntries = 0u;
        uint32_t totalVisitedDirtyPageTableEntries = 0u;
        uint32_t totalResidentCleanHits = 0u;
        uint32_t totalResidentDirtyHits = 0u;
        uint32_t totalRequestedPages = 0u;
        uint32_t totalDirtyPageTableEntries = 0u;
        uint32_t totalPredictiveInvalidatedPageTableEntries = 0u;
        uint32_t totalInvalidatedCurrentBoundsPageTableEntries = 0u;
        uint32_t totalInvalidatedPreviousBoundsPageTableEntries = 0u;
        for (uint32_t clipmapIndex = 0u; clipmapIndex < displayedClipmapCount; ++clipmapIndex) {
            totalVisitedPageTableEntries += stats.visitedPageTableEntries[clipmapIndex];
            totalVisitedDirtyPageTableEntries += stats.visitedDirtyPageTableEntries[clipmapIndex];
            totalResidentCleanHits += stats.markResidentCleanHits[clipmapIndex];
            totalResidentDirtyHits += stats.markResidentDirtyHits[clipmapIndex];
            totalRequestedPages += stats.requestedPages[clipmapIndex];
            totalDirtyPageTableEntries += stats.dirtyPageTableEntries[clipmapIndex];
            totalPredictiveInvalidatedPageTableEntries += stats.predictiveInvalidatedPageTableEntries[clipmapIndex];
            totalInvalidatedCurrentBoundsPageTableEntries += stats.invalidatedCurrentBoundsPageTableEntries[clipmapIndex];
            totalInvalidatedPreviousBoundsPageTableEntries += stats.invalidatedPreviousBoundsPageTableEntries[clipmapIndex];
        }
        ImGui::Text("Cache lifecycle: cleanHits=%u dirtyHits=%u requests=%u visitedPT=%u visitedDirtyPT=%u dirtyPT=%u",
            totalResidentCleanHits,
            totalResidentDirtyHits,
            totalRequestedPages,
            totalVisitedPageTableEntries,
            totalVisitedDirtyPageTableEntries,
            totalDirtyPageTableEntries);
        ImGui::Text("Request creators: predictiveInv=%u invalidateCurr=%u invalidatePrev=%u wrapClr=%u staleClr=%u",
            totalPredictiveInvalidatedPageTableEntries,
            totalInvalidatedCurrentBoundsPageTableEntries,
            totalInvalidatedPreviousBoundsPageTableEntries,
            std::accumulate(
                std::begin(stats.setupWrappedClearedPageTableEntries),
                std::end(stats.setupWrappedClearedPageTableEntries),
                0u),
            std::accumulate(
                std::begin(stats.setupStaleDirtyClearedPageTableEntries),
                std::end(stats.setupStaleDirtyClearedPageTableEntries),
                0u));
        ImGui::TextDisabled("Dirty PT is sampled at GatherStatsPass before ClearPages re-marks cleared pages dirty for the hierarchy build.");
        if (ImGui::BeginTable("##VirtualShadowStatsTable", 19, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("Clip");
            ImGui::TableSetupColumn("Selected");
            ImGui::TableSetupColumn("Proj Reject");
            ImGui::TableSetupColumn("Requests");
            ImGui::TableSetupColumn("Clean Hits");
            ImGui::TableSetupColumn("Dirty Hits");
            ImGui::TableSetupColumn("Wrap Clr");
            ImGui::TableSetupColumn("Stale Clr");
            ImGui::TableSetupColumn("Pre NZ PT");
            ImGui::TableSetupColumn("Pre Dirty PT");
            ImGui::TableSetupColumn("NonZero PT");
            ImGui::TableSetupColumn("Allocated PT");
            ImGui::TableSetupColumn("Visited PT");
            ImGui::TableSetupColumn("Visited Dirty");
            ImGui::TableSetupColumn("Dirty PT");
            ImGui::TableSetupColumn("NoWrite Clr");
            ImGui::TableSetupColumn("Pred Inv");
            ImGui::TableSetupColumn("Inv Curr");
            ImGui::TableSetupColumn("Inv Prev");
            ImGui::TableHeadersRow();

            for (uint32_t clipmapIndex = 0u; clipmapIndex < displayedClipmapCount; ++clipmapIndex) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Text("%u", clipmapIndex);
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%u", stats.selectedPixels[clipmapIndex]);
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%u", stats.projectionRejectedPixels[clipmapIndex]);
                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%u", stats.requestedPages[clipmapIndex]);
                ImGui::TableSetColumnIndex(4);
                ImGui::Text("%u", stats.markResidentCleanHits[clipmapIndex]);
                ImGui::TableSetColumnIndex(5);
                ImGui::Text("%u", stats.markResidentDirtyHits[clipmapIndex]);
                ImGui::TableSetColumnIndex(6);
                ImGui::Text("%u", stats.setupWrappedClearedPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(7);
                ImGui::Text("%u", stats.setupStaleDirtyClearedPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(8);
                ImGui::Text("%u", stats.preAllocateNonZeroPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(9);
                ImGui::Text("%u", stats.preAllocateDirtyPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(10);
                ImGui::Text("%u", stats.nonZeroPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(11);
                ImGui::Text("%u", stats.allocatedPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(12);
                ImGui::Text("%u", stats.visitedPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(13);
                ImGui::Text("%u", stats.visitedDirtyPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(14);
                ImGui::Text("%u", stats.dirtyPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(15);
                ImGui::Text("%u", stats.clearedUnwrittenDirtyPages[clipmapIndex]);
                ImGui::TableSetColumnIndex(16);
                ImGui::Text("%u", stats.predictiveInvalidatedPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(17);
                ImGui::Text("%u", stats.invalidatedCurrentBoundsPageTableEntries[clipmapIndex]);
                ImGui::TableSetColumnIndex(18);
                ImGui::Text("%u", stats.invalidatedPreviousBoundsPageTableEntries[clipmapIndex]);
            }

            ImGui::EndTable();
        }
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Reyes Pipeline");
    const auto drawReyesPhase = [](const char* label, const org::clod::CLodReyesTelemetry& telemetry) {
        if (!ImGui::CollapsingHeader(label, ImGuiTreeNodeFlags_DefaultOpen)) {
            return;
        }

        const uint32_t totalDiceInputs = telemetry.immediateDiceQueueEntryCount + telemetry.finalDiceQueueEntryCount;
        ImGui::Text("Phase index: %u", telemetry.phaseIndex);
        ImGui::Text("Classify: visible input=%u reyes-owned=%u bypass-full=%u immediate dice=%u",
            telemetry.visibleClusterInputCount,
            telemetry.ownedClusterOutputCount,
            telemetry.fullClusterOutputCount,
            telemetry.immediateDiceQueueEntryCount);
        ImGui::Text("Split: deepest level=%u max configured=%u split-routed dice=%u",
            telemetry.deepestSplitLevelReached,
            telemetry.configuredMaxSplitPassCount,
            telemetry.finalDiceQueueEntryCount);
        ImGui::Text("Split rejects: invalid domains=%u fallback-to-dice=%u frustum=%u shadow-dirty=%u child=%u",
            telemetry.invalidSplitPatchDomainCount,
            telemetry.splitCollapseFallbackDiceCount,
            telemetry.splitFrustumCullCount,
            telemetry.splitShadowDirtyCullCount,
            telemetry.splitChildCullCount);
        ImGui::Text("Dice: total queue inputs=%u valid patches=%u invalid domains=%u est triangles=%u est vertices=%u",
            totalDiceInputs,
            telemetry.dicedPatchCount,
            telemetry.invalidDicePatchDomainCount,
            telemetry.dicedTriangleEstimateCount,
            telemetry.dicedVertexEstimateCount);
        ImGui::Text("Raster work: entries=%u emitted patches=%u emitted microtriangles=%u overflow patches=%u overflow batches=%u",
            telemetry.rasterWorkEntryCount,
            telemetry.patchRasterizedPatchCount,
            telemetry.patchRasterizedMicroTriangleCount,
            telemetry.rasterWorkOverflowPatchCount,
            telemetry.rasterWorkOverflowBatchCount);
        ImGui::Text("Patch raster rejects: zeroCount=%u overflow=%u clip=%u area=%u bounds=%u clippedQuad=%u",
            telemetry.rasterZeroMicroTriangleCount,
            telemetry.rasterMicroTriangleOverflowCount,
            telemetry.rasterClipCullCount,
            telemetry.rasterPreAreaCullCount,
            telemetry.rasterEmptyBoundsCullCount,
            telemetry.rasterNearPlaneClippedQuadCount);
        ImGui::Text("Patch raster projected-triangles: windingSwaps=%u postSwapDegenerate=%u",
            telemetry.rasterWindingSwapCount,
            telemetry.rasterPostSwapNonNegativeAreaCount);
        ImGui::Text("Patch raster tiny-triangle fallback=%u",
            telemetry.rasterTinyTriangleFallbackCount);

        ImGui::TextUnformatted("Per split pass");
        for (uint32_t splitPassIndex = 0; splitPassIndex < org::clod::CLodReyesMaxSplitPassCount; ++splitPassIndex) {
            ImGui::Text(
                "  Split %u: input=%u children=%u diced=%u splitOverflow=%u diceOverflow=%u",
                splitPassIndex,
                telemetry.splitInputCounts[splitPassIndex],
                telemetry.splitChildOutputCounts[splitPassIndex],
                telemetry.splitDiceOutputCounts[splitPassIndex],
                telemetry.splitQueueOverflowCounts[splitPassIndex],
                telemetry.diceQueueOverflowCounts[splitPassIndex]);
        }
    };

    if (m_clodReyesTelemetryCapturePending) {
        ImGui::Text("Reyes capture status: pending...");
    }
    else if (!m_clodReyesTelemetryHasData) {
        ImGui::TextDisabled("No Reyes telemetry capture results yet.");
    }
    else {
        ImGui::Text("Reyes telemetry captures: %llu", static_cast<unsigned long long>(m_clodReyesTelemetryCaptureCount));
        drawReyesPhase("Reyes Phase 1", m_clodReyesTelemetryPhase1);
        drawReyesPhase("Reyes Phase 2", m_clodReyesTelemetryPhase2);
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Shadow Reyes Pipeline");
    if (m_shadowClodReyesTelemetryCapturePending) {
        ImGui::Text("Shadow Reyes capture status: pending...");
    }
    else if (!m_shadowClodReyesTelemetryHasData) {
        ImGui::TextDisabled("No shadow Reyes telemetry capture results yet.");
    }
    else {
        ImGui::Text("Shadow Reyes telemetry captures: %llu", static_cast<unsigned long long>(m_shadowClodReyesTelemetryCaptureCount));
        drawReyesPhase("Shadow Reyes Phase 1", m_shadowClodReyesTelemetryPhase1);
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Alpha Deep Visibility");
    if (m_clodAlphaTelemetryCapturePending) {
        ImGui::Text("Alpha capture status: pending...");
    }
    else if (!m_clodAlphaTelemetryHasData) {
        ImGui::TextDisabled("No alpha deep-visibility capture results yet.");
    }
    else {
        ImGui::Text("Allocated nodes: %u", m_clodAlphaNodeCount);
        ImGui::Text("Overflowed allocations: %u", m_clodAlphaOverflowCount);
        ImGui::Text("Truncated pixels: %u | Truncated nodes: %u",
            m_clodAlphaStats.truncatedPixelCount,
            m_clodAlphaStats.truncatedNodeCount);
        ImGui::Text("Resolved samples: %u", m_clodAlphaStats.totalResolvedSamples);
        ImGui::Text("Max raw node count/pixel: %u", m_clodAlphaStats.maxRawNodeCount);
        ImGui::Text("Max resolved samples/pixel: %u", m_clodAlphaStats.maxResolvedSamples);
    }
}

void CLodDebugPanel::DrawCLodLodHeightModeCombo()
{
    int modeIdx = static_cast<int>(m_currentCLodLodHeightMode);

    if (ImGui::Combo("CLod LOD Height", &modeIdx, org::clod::CLodLodHeightModeNames, org::clod::CLodLodHeightModeCount))
    {
        m_currentCLodLodHeightMode = static_cast<org::clod::CLodLodHeightMode>(modeIdx);
        setCLodLodHeightMode(m_currentCLodLodHeightMode);
    }
}

} // namespace br::render

namespace br::render {

    namespace {
        // The registrations of the panels with the service they were registered with. Only compared, never followed: a
        // registration cancels itself safely once its service went.
        struct PanelRegistry {
            std::mutex mutex;
            const org::modules::IDebugPanelService* service = nullptr;
            std::vector<org::modules::Registration> registrations;
        };

        PanelRegistry& Registry() {
            static PanelRegistry registry;
            return registry;
        }
    } // namespace

    void EnsureCLodDebugPanelsRegistered() {
        auto& service = CLodDebugPanelService();
        auto& registry = Registry();
        std::scoped_lock lock(registry.mutex);
        if (registry.service == &service && !registry.registrations.empty()) {
            return;
        }
        registry.registrations.clear();
        registry.service = &service;
        for (const std::string_view name : { kCLodTelemetryPanelName, kCLodCullingPanelName, kCLodRasterizationPanelName, kCLodVirtualShadowsPanelName }) {
            registry.registrations.push_back(service.RegisterPanel(std::string(name), [name] { CLodDebugPanel::Instance().Draw(name); }));
        }
    }

    bool DrawCLodDebugPanel(std::string_view name) {
        EnsureCLodDebugPanelsRegistered();
        bool drawn = false;
        CLodDrawDebugPanels([&](const std::string& panelName, const std::function<void()>& draw) {
            if (drawn || panelName != name) {
                return;
            }
            draw();
            drawn = true;
        });
        return drawn;
    }

    bool IsCLodDebugCapturePending() {
        return CLodDebugPanel::Instance().CapturePending();
    }

    void SetCLodDebugPanelGraphAvailable(bool available) {
        CLodDebugPanel::Instance().SetGraphAvailable(available);
    }

    void ResetCLodDebugPanels() {
        CLodDebugPanel::Instance().Reset();
    }

} // namespace br::render
