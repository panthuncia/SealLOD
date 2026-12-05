#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodFrame.h"

namespace org { struct IHostExecutionData; }
namespace clod { class ICLodInstanceChanges; }
namespace org::modules { class IModuleHost; class IDebugPanelService; class IModulePipelineService; class IShaderInterfaceService; struct PipelineShaderDefine; }

// CLod's way to its host's services (ORGModuleServices/Modules/): settings through ISettingsService and gauges and counters
// through ITelemetryService. Until a host is set, or for a service the host does not offer, the helpers use BasicRenderer's
// SettingsManager and basic_telemetry directly. BrModuleHost forwards to those same two, so the values never depend on whether
// or when a host was set. Every function here is safe to call from any thread.
namespace br::render {

	// The host CLod uses from now on; null returns to BasicRenderer's own. The host must outlive its use: clear it (or let a
	// CLodModuleHostScope go) after the renderer stopped, before the host is destroyed.
	void SetCLodModuleHost(org::modules::IModuleHost* host);
	org::modules::IModuleHost* CLodModuleHost();

	// Sets a host for its lifetime.
	class CLodModuleHostScope {
	public:
		explicit CLodModuleHostScope(org::modules::IModuleHost* host) { SetCLodModuleHost(host); }
		~CLodModuleHostScope() { SetCLodModuleHost(nullptr); }
		CLodModuleHostScope(const CLodModuleHostScope&) = delete;
		CLodModuleHostScope& operator=(const CLodModuleHostScope&) = delete;
	};

	// The debug panel service CLod registers its panels with: the host's, or CLod's own when no host is set or the host offers
	// none. The reference stays valid while the host does.
	org::modules::IDebugPanelService& CLodDebugPanelService();
	// The pipeline service CLod declares its pipelines and command signatures with: the host's, or BasicRenderer's own
	// (br::GetPipelineService) when no host is set or the host offers none. Process-wide, any thread.
	org::modules::IModulePipelineService& CLodPipelineService();
	// The shader interface service CLod's passes find the host's implementations of CLod's shader interfaces in
	// (CLodShaderInterfaces.h): the host's, or CLod's own when no host is set or the host offers none. CLod's own holds
	// BasicRenderer's implementations (RegisterBrCLodShaderInterfaces), so a renderer without a host declares what it always did.
	// A host's service holds what the host registered. Process-wide, any thread.
	org::modules::IShaderInterfaceService& CLodShaderInterfaceService();
	// The frame source CLod's passes read their frames from (CLodFrame.h): the one SetCLodFrameSource set, or BasicRenderer's own
	// (BrCLodFrameSource, over the renderer's UpdateContext) when none is set. Process-wide, any thread.
	const clod::ICLodFrameSource& CLodFrameSource();
	// The frame source CLod uses from now on; null returns to BasicRenderer's own. Set it before the renderer runs, and replace or
	// clear it only after it stopped: a reference CLodFrameSource returned is not kept alive by it.
	void SetCLodFrameSource(std::shared_ptr<const clod::ICLodFrameSource> source);

	// The defines the host's implementations of CLod's shading interfaces compile with (the AVBOIT shading pass's oit.shading
	// and the deep visibility resolve's lighting), for a frame's host pipeline flags (CLodFrame::hostPipelineFlags). They are
	// part of the pipelines CLod requests, so they must depend on nothing but the flags. BasicRenderer's own lighting defines
	// unless SetCLodHostShadingDefines set a provider. Any thread.
	std::vector<org::modules::PipelineShaderDefine> CLodHostShadingDefines(uint32_t hostPipelineFlags);
	using CLodHostShadingDefinesProvider = std::function<std::vector<org::modules::PipelineShaderDefine>(uint32_t hostPipelineFlags)>;
	// The provider CLodHostShadingDefines asks from now on; empty returns to BasicRenderer's. Set it before the renderer runs.
	void SetCLodHostShadingDefines(CLodHostShadingDefinesProvider provider);

	// The instance changes the shadow variant reads when its build gave none (CLodBuildContext::Inputs::movedShadowCasters): the
	// host's own query over this frame's moved shadow casters. BasicRenderer's builds it on the ECS world, so it needs the render
	// thread.
	std::shared_ptr<const clod::ICLodInstanceChanges> CLodDefaultMovedShadowCasters();

	// CLodFrameSource().ReadFrame(hostData): the frame of a pass's host data (an update, preparation or execution context's
	// hostData); null when there is none.
	inline std::shared_ptr<const clod::CLodFrame> ReadCLodFrame(const org::IHostExecutionData* hostData) {
		return CLodFrameSource().ReadFrame(hostData);
	}
	// CLodFrameSource().ReadBuildSeed(): inside a frame-graph build, the frame a pass declares from at Setup; null otherwise.
	inline std::shared_ptr<const clod::CLodFrame> ReadCLodBuildSeed() {
		return CLodFrameSource().ReadBuildSeed();
	}

	// Hands each panel registered with CLodDebugPanelService to drawPanel(name, draw), in registration order, for the renderer's
	// menu: those of CLod's own service, or of a BrModuleHost host (BrModuleHost::DrawDebugPanels, every module's panels). Another
	// host draws its panels itself, and this hands none. UI thread.
	void CLodDrawDebugPanels(const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel);

	// basic_telemetry::SetGauge / AddCounter / MaxGauge / Record / Enabled, by the same names. Profiling scopes and zones
	// (BASIC_TELEMETRY_SCOPE, BT_ZONE_SCOPE) stay on BasicTelemetry, a standalone library CLod may depend on.
	void CLodSetGauge(std::string_view name, int64_t value);
	void CLodAddCounter(std::string_view name, int64_t delta = 1);
	void CLodMaxGauge(std::string_view name, int64_t value);
	void CLodRecord(std::string_view name, uint64_t value);
	bool CLodTelemetryEnabled();

	// A setting's current value, read as SettingsManager's getter reads it (inside a settings snapshot scope, the snapshot's
	// copy). None when there is no such setting or it is of another kind. Integers of any width come back as int64_t.
	std::optional<bool> CLodTryGetBoolSetting(std::string_view name);
	std::optional<int64_t> CLodTryGetIntSetting(std::string_view name);
	// A float setting, as a double (exact for every float).
	std::optional<double> CLodTryGetFloatSetting(std::string_view name);

	// For a setting read again and again (each frame): looked up once, then each call reads the current value, through the
	// host's ISettingsService::MakeSettingReader when a host is set, SettingsManager's getter otherwise (which one is fixed
	// when the getter is made). Empty when there is no such setting or it is of another kind.
	std::function<bool()> CLodBoolSettingGetter(std::string_view name);
	std::function<int64_t()> CLodIntSettingGetter(std::string_view name);
	std::function<double()> CLodFloatSettingGetter(std::string_view name);

	// An enum setting as its underlying integer value, read as the getters above read theirs (snapshot-aware). Without a host,
	// the renderer's setting must be one of the CLod enum kinds (CLodOptions.h: CLodSoftwareRasterMode, CLodCullingBackend,
	// CLodVSMRasterMode, CLodTransparencyMode); a host reports enum settings as integers. None / empty as above.
	std::optional<int64_t> CLodTryGetEnumSettingValue(std::string_view name);
	std::function<int64_t()> CLodEnumSettingValueGetter(std::string_view name);

	// Typed forms of the two above. E must be the setting's own enum type: the integer is cast to it unchecked.
	template<class E>
	std::optional<E> CLodTryGetEnumSetting(std::string_view name) {
		static_assert(std::is_enum_v<E>, "CLodTryGetEnumSetting reads enum settings");
		const auto value = CLodTryGetEnumSettingValue(name);
		if (!value) return std::nullopt;
		return static_cast<E>(*value);
	}

	template<class E>
	std::function<E()> CLodEnumSettingGetter(std::string_view name) {
		static_assert(std::is_enum_v<E>, "CLodEnumSettingGetter reads enum settings");
		auto getter = CLodEnumSettingValueGetter(name);
		if (!getter) return {};
		return [getter = std::move(getter)]() -> E { return static_cast<E>(getter()); };
	}

} // namespace br::render
