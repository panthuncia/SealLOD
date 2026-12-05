#pragma once

#include <cstdint>

// The virtual shadow map's settings, by the ids a host registers them under (BasicRenderer registers them with its own
// settings). The VSM reads them through its host's settings service (VSM/VsmServices.h). The names keep their CLod prefix
// until the VSM's settings are renamed.

inline constexpr const char* CLodDisableVirtualShadowPageCachingSettingName = "clodDisableVirtualShadowPageCaching";
inline constexpr const char* CLodDirectionalVirtualShadowMaxBackingResolutionSettingName = "clodDirectionalVirtualShadowMaxBackingResolution";
inline constexpr const char* CLodDirectionalVirtualShadowMaxPhysicalPagesSettingName = "clodDirectionalVirtualShadowMaxPhysicalPages";
inline constexpr const char* CLodDirectionalVirtualShadowLodBiasSettingName = "clodDirectionalVirtualShadowLodBias";
inline constexpr const char* CLodDirectionalVirtualShadowAutoLodBiasSettingName = "clodDirectionalVirtualShadowAutoLodBias";
inline constexpr const char* CLodDirectionalVirtualShadowAutoLodBiasScaleSettingName = "clodDirectionalVirtualShadowAutoLodBiasScale";
inline constexpr const char* CLodDirectionalVirtualShadowPredictiveLodInvalidationSettingName = "clodDirectionalVirtualShadowPredictiveLodInvalidation";
inline constexpr const char* CLodDirectionalVirtualShadowPageRenderBudgetSettingName = "clodDirectionalVirtualShadowPageRenderBudget";
inline constexpr const char* CLodDirectionalVirtualShadowUpgradePageRenderBudgetSettingName = "clodDirectionalVirtualShadowUpgradePageRenderBudget";
// Frames a page waits after it was last rendered before a streaming upgrade may render it again. The upgrade stays
// pending meanwhile, so refinements that arrive in the wait share one re-render and none are lost. 0 disables.
inline constexpr const char* CLodVirtualShadowUpgradeCooldownFramesSettingName = "clodVirtualShadowUpgradeCooldownFrames";
// The light whose virtual shadow map the VSM debug views show, by light buffer index; 0xFFFFFFFF is the sun. A light
// that no longer has a virtual shadow map falls back to the sun.
inline constexpr const char* CLodVirtualShadowDebugLightSettingName = "clodVirtualShadowDebugLight";
// The lights that have a virtual shadow map this frame, for choosing one: their light buffer indices and labels, in
// the same order. Published by the renderer when they change.
inline constexpr const char* CLodVirtualShadowDebugLightIndicesSettingName = "clodVirtualShadowDebugLightIndices";
inline constexpr const char* CLodVirtualShadowDebugLightLabelsSettingName = "clodVirtualShadowDebugLightLabels";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverSubpageModeSettingName = "clodDirectionalVirtualShadowReceiverSubpageMode";
inline constexpr uint32_t CLodVirtualShadowReceiverSubpageModeOff = 0u;
inline constexpr uint32_t CLodVirtualShadowReceiverSubpageMode4x4 = 4u;
inline constexpr uint32_t CLodVirtualShadowReceiverSubpageMode8x8 = 8u;
inline constexpr const char* CLodDirectionalVirtualShadowDynamicContentFilterSettingName = "clodDirectionalVirtualShadowDynamicContentFilter";
inline constexpr const char* CLodDirectionalVirtualShadowSourceAngleDegreesSettingName = "clodDirectionalVirtualShadowSourceAngleDegrees";
// How many local light faces (a spot light is one, a point light six) get virtual shadow maps at once, at most
// CLodVirtualShadowMaxLocalFaceCount. 0 shadows no spot or point light.
inline constexpr const char* CLodLocalVirtualShadowMaxFacesSettingName = "clodLocalVirtualShadowMaxFaces";
// Added to the mip a local light face's receivers request: positive is coarser.
inline constexpr const char* CLodLocalVirtualShadowLodBiasSettingName = "clodLocalVirtualShadowLodBias";
// Added to CLodLocalVirtualShadowLodBias for a face whose light moved in the last CLodVirtualShadowLocalMovingHoldFrames
// frames. A moving light's faces start over every frame, so every page they need renders every frame: drawing them
// coarser keeps that bounded. The finer pages follow once the light stops.
inline constexpr const char* CLodLocalVirtualShadowMovingLodBiasSettingName = "clodLocalVirtualShadowMovingLodBias";
// Diagnostic: every local light face starts over every frame and counts as moving, as if its light moved. Measures the
// cost of moving lights repeatably with the lights held still.
inline constexpr const char* CLodLocalVirtualShadowForceInvalidateSettingName = "clodLocalVirtualShadowForceInvalidate";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtRayCountDirectionalSettingName = "clodDirectionalVirtualShadowSmrtRayCountDirectional";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtSamplesPerRayDirectionalSettingName = "clodDirectionalVirtualShadowSmrtSamplesPerRayDirectional";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegreesSettingName = "clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtRayLengthScaleDirectionalSettingName = "clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtMaxTraceDistanceWorldSettingName = "clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtMaxLateralTexelsSettingName = "clodDirectionalVirtualShadowSmrtMaxLateralTexels";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceEnabledSettingName = "clodDirectionalVirtualShadowReceiverTraceEnabled";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceSampleCountSettingName = "clodDirectionalVirtualShadowReceiverTraceSampleCount";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceMaxDistanceWorldSettingName = "clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceUncertaintyScaleSettingName = "clodDirectionalVirtualShadowReceiverTraceUncertaintyScale";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceDepthSafetyScaleSettingName = "clodDirectionalVirtualShadowReceiverTraceDepthSafetyScale";
inline constexpr const char* CLodSkinnedShadowDynamicClipmapCountOverrideSettingName = "clodSkinnedShadowDynamicClipmapCountOverride";
