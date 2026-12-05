#include "BasicRenderer/Extensions/VirtualGeometry/CLodSettings.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <type_traits>
#include <utility>

#include <spdlog/spdlog.h>

#include <ORGModuleServices/Modules/ModuleHost.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodDiagnostics.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Pipeline/RendererSettings.h"

namespace br::render {

	namespace {

		namespace modules = org::modules;

		// The debug requesters' toggles (RendererCLodTelemetryRequests.cpp reads them by these names).
		constexpr const char* kVisibilityTelemetryDebugSettingName = "clodVisibilityTelemetryDebug";
		constexpr const char* kVirtualShadowTelemetryDebugSettingName = "clodVirtualShadowTelemetryDebug";

		bool ReadTruthyEnvironmentFlag(const char* name) {
			char* value = nullptr;
			size_t valueSize = 0;
			if (_dupenv_s(&value, &valueSize, name) != 0 || value == nullptr) {
				return false;
			}
			const bool result = std::strcmp(value, "1") == 0 || _stricmp(value, "true") == 0 || _stricmp(value, "yes") == 0 ||
				_stricmp(value, "on") == 0;
			std::free(value);
			return result;
		}

		uint32_t ReadUintEnvironmentValue(const char* name, uint32_t fallback) {
			char* value = nullptr;
			size_t valueSize = 0;
			if (_dupenv_s(&value, &valueSize, name) != 0 || value == nullptr) {
				return fallback;
			}
			char* end = nullptr;
			const unsigned long parsed = std::strtoul(value, &end, 10);
			const bool valid = end != value && *end == '\0' && parsed <= UINT32_MAX;
			std::free(value);
			return valid ? static_cast<uint32_t>(parsed) : fallback;
		}

		std::vector<std::string> EnumNames(const char* const* names, int count) {
			return std::vector<std::string>(names, names + count);
		}

		// One declaration, its default converted to T as SettingsManager::registerSetting<T> converted it.
		template<class T>
		CLodSettingDecl Decl(const char* name, T value, const char* category, const char* description) {
			CLodSettingDecl decl;
			decl.name = name;
			decl.defaultValue = CLodSettingDefault(std::in_place_type<T>, std::move(value));
			if constexpr (std::is_same_v<T, uint32_t>) decl.minimum = 0.0;
			decl.category = category;
			decl.description = description;
			return decl;
		}

		CLodSettingDecl Ranged(CLodSettingDecl decl, std::optional<double> minimum, std::optional<double> maximum) {
			decl.minimum = minimum;
			decl.maximum = maximum;
			return decl;
		}

		CLodSettingDecl Named(CLodSettingDecl decl, std::vector<std::string> names) {
			decl.enumNames = std::move(names);
			return decl;
		}

		constexpr const char* kCulling = "CLod/Culling";
		constexpr const char* kLod = "CLod/LOD";
		constexpr const char* kRaster = "CLod/Rasterization";
		constexpr const char* kReyes = "CLod/Reyes";
		constexpr const char* kTransparency = "CLod/Transparency";
		constexpr const char* kStreaming = "CLod/Streaming";
		constexpr const char* kWind = "CLod/Wind";
		constexpr const char* kShadows = "CLod/VirtualShadows";
		constexpr const char* kDebug = "CLod/Debug";

		template<class T>
		modules::SettingValue ToModuleValue(const T& value) {
			if constexpr (std::is_same_v<T, bool>) return modules::SettingValue{ value };
			else if constexpr (std::is_same_v<T, float>) return modules::SettingValue{ static_cast<double>(value) };
			else if constexpr (std::is_enum_v<T>) return modules::SettingValue{ static_cast<int64_t>(static_cast<std::underlying_type_t<T>>(value)) };
			else return modules::SettingValue{ static_cast<int64_t>(value) };
		}

	} // namespace

	std::vector<CLodSettingDecl> MakeCLodSettingDeclarations(const CLodSettingHostDefaults& hostDefaults) {
		std::vector<CLodSettingDecl> d;
		d.reserve(80);

		d.push_back(Ranged(Decl<int32_t>(CLodSkinnedShadowDynamicClipmapCountOverrideSettingName, -1, kShadows,
			"Clipmaps the dynamic skinned shadow casters render into; -1 keeps the computed count."), -1.0, std::nullopt));

		d.push_back(Named(Decl<CLodCullingBackend>(CLodCullingBackendSettingName, CLodCullingBackend::PureCompute, kCulling,
			"Culling backend: work graph or pure compute."), EnumNames(CLodCullingBackendNames, CLodCullingBackendCount)));
		d.push_back(Named(Decl<CLodSoftwareRasterMode>(CLodSoftwareRasterModeSettingName, CLodSoftwareRasterMode::Compute, kRaster,
			"Software raster for small clusters in the visibility and alpha passes."),
			EnumNames(CLodSoftwareRasterModeNames, CLodSoftwareRasterModeCount)));
		d.push_back(Named(Decl<CLodVSMRasterMode>(CLodVSMRasterModeSettingName, CLodVSMRasterMode::Standard, kRaster,
			"Virtual shadow map raster mode."), EnumNames(CLodVSMRasterModeNames, CLodVSMRasterModeCount)));
		d.push_back(Named(Decl<CLodTransparencyMode>(CLodTransparencyModeSettingName, CLodTransparencyMode::Disabled, kTransparency,
			"Transparency technique."), EnumNames(CLodTransparencyModeNames, CLodTransparencyModeCount)));
		d.push_back(Named(Decl<CLodLodHeightMode>(CLodLodHeightModeSettingName, CLodLodHeightMode::RenderHeight, kLod,
			"The image height LOD error is measured against."), EnumNames(CLodLodHeightModeNames, CLodLodHeightModeCount)));
		d.push_back(Decl<bool>(CLodDisableNonVoxelVisibilitySettingName, ReadTruthyEnvironmentFlag("SARP_CLOD_DISABLE_NON_VOXEL_VISIBILITY"),
			kDebug, "Draws only voxel clusters (SARP_CLOD_DISABLE_NON_VOXEL_VISIBILITY)."));
		d.push_back(Decl<bool>(CLodReyesGeometricNormalSettingName, true, kReyes, "Reyes patches shade with their geometric normal."));
		d.push_back(Ranged(Decl<float>(CLodReyesObjectNormalMapBlendSettingName, CLodReyesObjectNormalMapBlendDefault, kReyes,
			"Blend of the object normal map into Reyes normals."), 0.0, 1.0));
		d.push_back(Ranged(Decl<float>(CLodReyesTerrainNormalBlendSettingName, CLodReyesTerrainNormalBlendDefault, kReyes,
			"Blend of the terrain normal into Reyes normals."), 0.0, 1.0));
		d.push_back(Decl<uint32_t>(CLodReyesTerrainNormalMipBiasSettingName, CLodReyesTerrainNormalMipBiasDefault, kReyes,
			"Mip bias of the terrain normal Reyes reads."));
		d.push_back(Decl<float>(CLodReyesDiceRatePixelsSettingName, CLodReyesDiceRatePixelsDefault, kReyes, "Reyes dice rate in pixels."));
		d.push_back(Decl<bool>(CLodReyesUseAabbOcclusionSettingName, false, kReyes, "Reyes occlusion tests patch bounding boxes."));
		d.push_back(Decl<bool>(CLodWorkGraphReyesVisibilitySettingName, false, kReyes, "Reyes visibility through the work graph."));
		d.push_back(Decl<bool>(CLodWorkGraphRigidOnlySettingName, false, kCulling, "The work graph culls rigid instances only."));
		d.push_back(Decl<uint32_t>(CLodSoftwareRasterDiameterThresholdSettingName, 16u, kRaster,
			"Clusters below this screen diameter (pixels) take the software raster."));
		d.push_back(Decl<uint32_t>(CLodVirtualShadowSoftwareRasterDiameterThresholdSettingName, 32u, kRaster,
			"Virtual shadow clusters below this diameter take the software raster."));
		d.push_back(Decl<uint32_t>(CLodForceTraversalDepthRootSettingName, CLodForceTraversalDepthRootDisabled, kDebug,
			"Forces traversal to start at this depth; the maximum value is off."));
		d.push_back(Decl<uint32_t>(CLodVisibleClusterCapacitySettingName, CLodDefaultVisibleClusterCapacity, kCulling,
			"Capacity of the visible cluster buffer, in clusters."));
		d.push_back(Decl<bool>(CLodFrustumCullingSettingName, true, kCulling, "Frustum culling of clusters."));
		d.push_back(Decl<float>(CLodLodErrorPixelsSettingName, 1.0f, kLod, "LOD error threshold in pixels."));
		// Error-channel LOD selection (CLodCommon.h). SARP_CLOD_LOD_APPEARANCE_WEIGHT and SARP_CLOD_LOD_GEOMETRIC_CHANNEL
		// (0 quadric, 1 measured, 2 max) set the starting values for headless runs.
		d.push_back(Decl<float>(CLodLodAppearanceWeightSettingName, [] {
			const char* value = std::getenv("SARP_CLOD_LOD_APPEARANCE_WEIGHT");
			const float weight = value ? static_cast<float>(std::atof(value)) : 0.0f;
			return std::isfinite(weight) && weight > 0.0f ? weight : 0.0f;
		}(), kLod, "Weight of the appearance error channel in LOD selection."));
		d.push_back(Ranged(Decl<uint32_t>(CLodLodGeometricChannelSettingName, [] {
			const char* value = std::getenv("SARP_CLOD_LOD_GEOMETRIC_CHANNEL");
			const int channel = value ? std::atoi(value) : 0;
			return channel >= 0 && channel <= static_cast<int>(CLodLodGeometricChannelMax) ? static_cast<uint32_t>(channel) : 0u;
		}(), kLod, "Geometric error channel: 0 quadric, 1 measured, 2 the larger."), 0.0, static_cast<double>(CLodLodGeometricChannelMax)));
		d.push_back(Decl<float>(CLodNormalSpreadRoughnessScaleSettingName, [] {
			const char* value = std::getenv("SARP_CLOD_NORMAL_SPREAD_ROUGHNESS");
			const float scale = value ? static_cast<float>(std::atof(value)) : 1.0f;
			return std::isfinite(scale) && scale > 0.0f ? scale : 0.0f;
		}(), kLod, "Scale of the roughness added for a simplified cluster's normal spread."));
		d.push_back(Decl<float>(CLodNormalSpreadRoughnessCapSettingName, [] {
			const char* value = std::getenv("SARP_CLOD_NORMAL_SPREAD_ROUGHNESS_CAP");
			const float cap = value ? static_cast<float>(std::atof(value)) : 1.0f;
			return std::isfinite(cap) && cap > 0.0f ? cap : 0.0f;
		}(), kLod, "Cap of the roughness added for normal spread."));
		for (const auto& [name, variable] : { std::pair{ CLodDebugMaterialRoughnessSettingName, "SARP_CLOD_DEBUG_MATERIAL_ROUGHNESS" },
				 std::pair{ CLodDebugMaterialMetallicSettingName, "SARP_CLOD_DEBUG_MATERIAL_METALLIC" } }) {
			const char* value = std::getenv(variable);
			const float parsed = value ? static_cast<float>(std::atof(value)) : -1.0f;
			d.push_back(Ranged(Decl<float>(name, std::isfinite(parsed) && parsed >= 0.0f ? std::min(parsed, 1.0f) : -1.0f, kDebug,
				"Overrides every material's value when 0 to 1; -1 is off."), -1.0, 1.0));
		}
		d.push_back(Decl<uint32_t>(CLodPureComputePhase2ExpansionFactorSettingName, CLodPureComputePhase2ExpansionFactorDefault, kCulling,
			"Pure compute phase-2 bucket size."));
		d.push_back(Decl<uint32_t>(CLodPureComputeReplayExpansionFactorSettingName, CLodPureComputeReplayExpansionFactorDefault, kCulling,
			"Pure compute replay expansion factor."));

		d.push_back(Decl<bool>(kVisibilityTelemetryDebugSettingName, false, kDebug, "Keeps the visibility telemetry requested."));
		d.push_back(Decl<bool>(kVirtualShadowTelemetryDebugSettingName, false, kDebug, "Keeps the virtual shadow telemetry requested."));
		d.push_back(Decl<uint32_t>(CLodStreamingCpuUploadBudgetSettingName, 500u, kStreaming, "Streaming CPU upload requests per frame."));
		d.push_back(Decl<bool>(CLodStreamingEnableDirectStorageSettingName, true, kStreaming, "Streaming reads through DirectStorage."));
		d.push_back(Decl<bool>(CLodDisableReyesRasterizationSettingName, hostDefaults.reyesRasterizationDisabled, kReyes,
			"Disables Reyes tessellation and VSM Reyes routing."));
		d.push_back(Decl<bool>(CLodDisableVirtualShadowPageCachingSettingName, false, kShadows, "Re-renders every virtual shadow page each frame."));
		d.push_back(Decl<uint32_t>(CLodDirectionalVirtualShadowMaxBackingResolutionSettingName, CLodVirtualShadowDefaultBackingResolution, kShadows,
			"Directional VSM backing resolution."));
		d.push_back(Decl<uint32_t>(CLodDirectionalVirtualShadowMaxPhysicalPagesSettingName,
			ReadUintEnvironmentValue("SARP_CLOD_VSM_MAX_PHYSICAL_PAGES", 4096u), kShadows, "Directional VSM physical pages."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowLodBiasSettingName, CLodVirtualShadowDefaultDirectionalLodBias, kShadows,
			"Directional VSM texel density bias, in mips."));
		d.push_back(Decl<bool>(CLodDirectionalVirtualShadowAutoLodBiasSettingName, !ReadTruthyEnvironmentFlag("SARP_CLOD_VSM_DISABLE_AUTO_LOD_BIAS"),
			kShadows, "Automatic directional VSM LOD bias from the page budget."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowAutoLodBiasScaleSettingName, 1.0f, kShadows, "Scale of the automatic bias."));
		d.push_back(Decl<bool>(CLodDirectionalVirtualShadowPredictiveLodInvalidationSettingName, true, kShadows,
			"Invalidates shadow pages on streaming upgrades."));
		d.push_back(Decl<uint32_t>(CLodDirectionalVirtualShadowPageRenderBudgetSettingName, ReadUintEnvironmentValue("SARP_CLOD_VSM_PAGE_BUDGET", 500u),
			kShadows, "New and invalidated pages rendered per frame; 0 is unlimited."));
		d.push_back(Decl<uint32_t>(CLodDirectionalVirtualShadowUpgradePageRenderBudgetSettingName,
			ReadUintEnvironmentValue("SARP_CLOD_VSM_UPGRADE_PAGE_BUDGET", 500u), kShadows, "Pages re-rendered per frame for upgrades; 0 is unlimited."));
		d.push_back(Decl<uint32_t>(CLodVirtualShadowUpgradeCooldownFramesSettingName, ReadUintEnvironmentValue("SARP_CLOD_VSM_UPGRADE_COOLDOWN_FRAMES", 8u),
			kShadows, "Frames a page waits before an upgrade renders it again; 0 disables."));
		d.push_back(Decl<uint32_t>(CLodVirtualShadowDebugLightSettingName, ReadUintEnvironmentValue("SARP_CLOD_VSM_DEBUG_LIGHT", 0xFFFFFFFFu), kDebug,
			"The light the VSM debug outputs show; the maximum value is the sun."));
		d.push_back(Decl<std::vector<uint32_t>>(CLodVirtualShadowDebugLightIndicesSettingName, {}, kDebug, "Lights that have a virtual shadow map."));
		d.push_back(Decl<std::vector<std::string>>(CLodVirtualShadowDebugLightLabelsSettingName, {}, kDebug, "Labels of those lights."));
		d.push_back(Decl<uint32_t>(CLodDirectionalVirtualShadowReceiverSubpageModeSettingName, CLodVirtualShadowReceiverSubpageModeOff, kShadows,
			"Receiver subpage mode."));
		d.push_back(Decl<bool>(CLodDynamicWindBoundsCacheEnabledSettingName, false, kWind, "Caches wind-deformed cluster bounds."));
		d.push_back(Decl<uint32_t>(CLodDynamicWindBoundsCacheMiBSettingName, 16u, kWind, "Size of the wind bounds cache, MiB."));
		d.push_back(Decl<bool>(CLodDynamicWindVertexCacheEnabledSettingName, false, kWind, "Caches wind-deformed vertices."));
		d.push_back(Decl<uint32_t>(CLodDynamicWindVertexCacheMiBSettingName, 64u, kWind, "Size of the wind vertex cache, MiB."));
		d.push_back(Decl<bool>(CLodDirectionalVirtualShadowDynamicContentFilterSettingName, false, kShadows, "Filters dynamic content from the directional VSM."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowSourceAngleDegreesSettingName, CLodVirtualShadowDefaultDirectionalSourceAngleDegrees, kShadows,
			"Directional light source angle, degrees."));
		d.push_back(Decl<uint32_t>(CLodLocalVirtualShadowMaxFacesSettingName, CLodVirtualShadowDefaultLocalMaxFaces, kShadows, "Local light VSM faces."));
		d.push_back(Decl<float>(CLodLocalVirtualShadowLodBiasSettingName, CLodVirtualShadowDefaultLocalLodBias, kShadows, "Local VSM LOD bias, mips."));
		d.push_back(Decl<float>(CLodLocalVirtualShadowMovingLodBiasSettingName, CLodVirtualShadowDefaultLocalMovingLodBias, kShadows,
			"Local VSM coarsening for moving lights, mips."));
		d.push_back(Decl<bool>(CLodLocalVirtualShadowForceInvalidateSettingName, false, kShadows, "Invalidates every local VSM face each frame."));
		d.push_back(Decl<uint32_t>(CLodDirectionalVirtualShadowSmrtRayCountDirectionalSettingName, CLodVirtualShadowDefaultSmrtRayCountDirectional, kShadows,
			"SMRT rays per pixel."));
		d.push_back(Decl<uint32_t>(CLodDirectionalVirtualShadowSmrtSamplesPerRayDirectionalSettingName, CLodVirtualShadowDefaultSmrtSamplesPerRayDirectional,
			kShadows, "SMRT samples per ray."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegreesSettingName, CLodVirtualShadowDefaultSmrtMaxRayAngleFromLightDegrees,
			kShadows, "SMRT maximum ray angle from the light, degrees."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowSmrtRayLengthScaleDirectionalSettingName, CLodVirtualShadowDefaultSmrtRayLengthScaleDirectional,
			kShadows, "SMRT ray length scale."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowSmrtMaxTraceDistanceWorldSettingName, CLodVirtualShadowDefaultSmrtMaxTraceDistanceWorld, kShadows,
			"SMRT maximum trace distance, world units."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowSmrtMaxLateralTexelsSettingName, CLodVirtualShadowDefaultSmrtMaxLateralTexels, kShadows,
			"SMRT maximum lateral distance, texels."));
		d.push_back(Decl<bool>(CLodDirectionalVirtualShadowReceiverTraceEnabledSettingName, CLodVirtualShadowDefaultReceiverTraceEnabled, kShadows,
			"Adaptive receiver screen trace."));
		d.push_back(Decl<uint32_t>(CLodDirectionalVirtualShadowReceiverTraceSampleCountSettingName, CLodVirtualShadowDefaultReceiverTraceSampleCount,
			kShadows, "Receiver trace samples."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowReceiverTraceMaxDistanceWorldSettingName, CLodVirtualShadowDefaultReceiverTraceMaxDistanceWorld,
			kShadows, "Receiver trace distance cap, world units."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowReceiverTraceUncertaintyScaleSettingName, CLodVirtualShadowDefaultReceiverTraceUncertaintyScale,
			kShadows, "Receiver trace uncertainty scale."));
		d.push_back(Decl<float>(CLodDirectionalVirtualShadowReceiverTraceDepthSafetyScaleSettingName, CLodVirtualShadowDefaultReceiverTraceDepthSafetyScale,
			kShadows, "Receiver trace depth safety scale."));
		d.push_back(Decl<uint32_t>(CLodReyesResourceBudgetBytesSettingName, 512u * 1024u * 1024u * 1u, kReyes, "Reyes resource budget, bytes."));
		return d;
	}

	std::optional<org::modules::SettingDesc> ToModuleSettingDesc(const CLodSettingDecl& decl) {
		std::optional<modules::SettingDesc> out;
		std::visit([&](const auto& value) {
			using T = std::decay_t<decltype(value)>;
			if constexpr (std::is_same_v<T, std::vector<uint32_t>> || std::is_same_v<T, std::vector<std::string>>) {
				return;
			}
			else {
				modules::SettingDesc desc;
				desc.id = decl.name;
				if constexpr (std::is_same_v<T, bool>) desc.type = modules::SettingType::Bool;
				else if constexpr (std::is_same_v<T, float>) desc.type = modules::SettingType::Float;
				else if constexpr (std::is_enum_v<T>) desc.type = modules::SettingType::Enum;
				else desc.type = modules::SettingType::Int;
				desc.defaultValue = ToModuleValue(value);
				desc.minimum = decl.minimum;
				desc.maximum = decl.maximum;
				desc.enumNames = decl.enumNames;
				desc.category = decl.category;
				desc.description = decl.description;
				out = std::move(desc);
			}
		}, decl.defaultValue);
		return out;
	}

	size_t RegisterCLodSettings(org::modules::ISettingsService& settings, const CLodSettingHostDefaults& hostDefaults) {
		size_t refused = 0;
		for (const auto& decl : MakeCLodSettingDeclarations(hostDefaults)) {
			const auto desc = ToModuleSettingDesc(decl);
			if (!desc) continue;
			if (!settings.RegisterSetting(*desc)) {
				++refused;
				spdlog::warn("CLod setting '{}' was refused by the module host", decl.name);
			}
		}
		return refused;
	}

	void RegisterCLodWithModuleHost() {
		static std::mutex mutex;
		static org::modules::IModuleHost* registeredHost = nullptr;
		if (auto* host = CLodModuleHost()) {
			std::scoped_lock lock(mutex);
			if (host != registeredHost) {
				// Once per host: a later registration of the same ids keeps the values the host holds, but the table's environment
				// reads need not run for every graph build.
				if (auto* settings = host->GetService<org::modules::ISettingsService>()) {
					RegisterCLodSettings(*settings);
				}
				registeredHost = host;
			}
		}
		clod::EnsureCLodDebugPanelsRegistered();
	}

} // namespace br::render
