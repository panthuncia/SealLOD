#pragma once

#include <functional>
#include <memory>
#include <string>

#include <CLod/Runtime/CLodHost.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodFrame.h"

namespace org { struct IHostExecutionData; }
namespace org::modules { class IModuleHost; }

// BasicRenderer as CLod's host. CLod reads its host through the services installed with clod::InstallCLodHostServices
// (CLod/Runtime/CLodHost.h); BasicRenderer installs its own (MakeBrCLodHostServices) over the module host an application set
// (SetCLodModuleHost), or over BrDefaultModuleHost when none was set, before the renderer runs (EnsureBrCLodHostServices, from
// Renderer::Initialize). The accessors are CLod's, named here for BasicRenderer's code.
namespace br::render {

	using clod::CLodAddCounter;
	using clod::CLodBoolSettingGetter;
	using clod::CLodDebugPanelService;
	using clod::CLodDefaultMovedShadowCasters;
	using clod::CLodEnumSettingGetter;
	using clod::CLodEnumSettingValueGetter;
	using clod::CLodFloatSettingGetter;
	using clod::CLodFrameSource;
	using clod::CLodHostShadingDefines;
	using clod::CLodIntSettingGetter;
	using clod::CLodMaxGauge;
	using clod::CLodModuleHost;
	using clod::CLodPipelineService;
	using clod::CLodRecord;
	using clod::CLodSetGauge;
	using clod::CLodShaderInterfaceService;
	using clod::CLodTelemetryEnabled;
	using clod::CLodTryGetBoolSetting;
	using clod::CLodTryGetEnumSetting;
	using clod::CLodTryGetEnumSettingValue;
	using clod::CLodTryGetFloatSetting;
	using clod::CLodTryGetIntSetting;

	// The module host BasicRenderer's CLod, VSM and transparency code use when the application set none: a BrModuleHost with
	// BasicRenderer's implementations of CLod's and the transparency module's shader interfaces registered. Process-wide, never
	// destroyed before exit.
	org::modules::IModuleHost& BrDefaultModuleHost();

	// BasicRenderer's services for CLod over `host` (null: BrDefaultModuleHost): its frame source (BrCLodFrameSource, over the
	// renderer's UpdateContext), task scheduler, device, lighting defines and moved shadow caster query.
	clod::CLodHostServices MakeBrCLodHostServices(org::modules::IModuleHost* host);

	// Installs MakeBrCLodHostServices(host): CLod uses `host` from now on; null returns to BrDefaultModuleHost. The host must
	// outlive its use: clear it (or let a CLodModuleHostScope go) after the renderer stopped, before the host is destroyed.
	void SetCLodModuleHost(org::modules::IModuleHost* host);
	// Installs MakeBrCLodHostServices(nullptr) unless services are installed already.
	void EnsureBrCLodHostServices();

	// Sets a host for its lifetime.
	class CLodModuleHostScope {
	public:
		explicit CLodModuleHostScope(org::modules::IModuleHost* host) { SetCLodModuleHost(host); }
		~CLodModuleHostScope() { SetCLodModuleHost(nullptr); }
		CLodModuleHostScope(const CLodModuleHostScope&) = delete;
		CLodModuleHostScope& operator=(const CLodModuleHostScope&) = delete;
	};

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
	// menu: every module's panels when the host is a BrModuleHost (BrModuleHost::DrawDebugPanels), CLod's own when the host
	// offers no panel service. Another host draws its panels itself, and this hands none. UI thread.
	void CLodDrawDebugPanels(const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel);

} // namespace br::render
