#pragma once

#include <functional>
#include <memory>
#include <string>

#include <ORGClusterLOD/Runtime/CLodHost.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodFrame.h"

namespace org { struct IHostExecutionData; }
namespace org::modules { class IModuleHost; }

// BasicRenderer as CLod's host. CLod reads its host through the services installed with org::clod::InstallCLodHostServices
// (ORGClusterLOD/Runtime/CLodHost.h); BasicRenderer installs its own (MakeBrCLodHostServices) over the module host an application set
// (SetCLodModuleHost), or over BrDefaultModuleHost when none was set, before the renderer runs (EnsureBrCLodHostServices, from
// Renderer::Initialize). The accessors are CLod's, named here for BasicRenderer's code.
namespace br::render {

	using org::clod::CLodAddCounter;
	using org::clod::CLodBoolSettingGetter;
	using org::clod::CLodDebugPanelService;
	using org::clod::CLodDefaultMovedShadowCasters;
	using org::clod::CLodEnumSettingGetter;
	using org::clod::CLodEnumSettingValueGetter;
	using org::clod::CLodFloatSettingGetter;
	using org::clod::CLodFrameSource;
	using org::clod::CLodHostShadingDefines;
	using org::clod::CLodIntSettingGetter;
	using org::clod::CLodMaxGauge;
	using org::clod::CLodModuleHost;
	using org::clod::CLodPipelineService;
	using org::clod::CLodRecord;
	using org::clod::CLodSetGauge;
	using org::clod::CLodShaderInterfaceService;
	using org::clod::CLodTelemetryEnabled;
	using org::clod::CLodTryGetBoolSetting;
	using org::clod::CLodTryGetEnumSetting;
	using org::clod::CLodTryGetEnumSettingValue;
	using org::clod::CLodTryGetFloatSetting;
	using org::clod::CLodTryGetIntSetting;

	// The module host BasicRenderer's CLod, VSM and transparency code use when the application set none: a BrModuleHost with
	// BasicRenderer's implementations of CLod's and the transparency module's shader interfaces registered. Process-wide, never
	// destroyed before exit.
	org::modules::IModuleHost& BrDefaultModuleHost();

	// BasicRenderer's services for CLod over `host` (null: BrDefaultModuleHost): its frame source (BrCLodFrameSource, over the
	// renderer's UpdateContext), task scheduler, device, lighting defines and moved shadow caster query.
	org::clod::CLodHostServices MakeBrCLodHostServices(org::modules::IModuleHost* host);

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

	using org::clod::ReadCLodBuildSeed;
	using org::clod::ReadCLodFrame;

	// Hands each panel registered with CLodDebugPanelService to drawPanel(name, draw), in registration order, for the renderer's
	// menu: every module's panels when the host is a BrModuleHost (BrModuleHost::DrawDebugPanels), CLod's own when the host
	// offers no panel service. Another host draws its panels itself, and this hands none. UI thread.
	void CLodDrawDebugPanels(const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel);

} // namespace br::render
