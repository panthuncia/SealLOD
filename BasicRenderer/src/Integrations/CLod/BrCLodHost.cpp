// BasicRenderer's services for CLod (CLodHost.h): its module host, frame source, task scheduler, device, lighting defines and
// moved shadow caster query, installed with clod::InstallCLodHostServices.
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"

#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <ORGModuleServices/Modules/DefaultModuleHost.h>
#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include "BasicRenderer/Modules/BrModuleHost.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/CLod/BrCLodFrameSource.h"
#include "Integrations/CLod/BrCLodInstanceChanges.h"
#include "Integrations/CLod/BrCLodPublishedState.h"
#include "Integrations/CLod/BrCLodRuntime.h"
#include "Transparency/Integration/BrOitShaderInterfaces.h"
#include "Runtime/Device/DeviceManager.h"
#include "Pipeline/PipelineState/PSOManager.h"

namespace br::render {

	namespace {

		namespace modules = org::modules;

		// BasicRenderer's lighting defines, as its own deferred and forward pipelines take them (no material features).
		std::vector<modules::PipelineShaderDefine> BrShadingDefines(uint32_t hostPipelineFlags) {
			std::vector<modules::PipelineShaderDefine> out;
			for (const auto& define : PSOManager::GetInstance().GetShaderDefines(hostPipelineFlags, MaterialCompileNone))
				out.push_back({ define.Name ? define.Name : L"", define.Value ? define.Value : L"" });
			return out;
		}

		std::mutex g_installMutex;

	} // namespace

	org::modules::IModuleHost& BrDefaultModuleHost() {
		static br::BrModuleHost& host = [] () -> br::BrModuleHost& {
			static br::BrModuleHost own;
			if (auto* interfaces = own.GetService<modules::IShaderInterfaceService>()) {
				RegisterBrCLodShaderInterfaces(*interfaces);
				RegisterBrOitShaderInterfaces(*interfaces);
			}
			return own;
		}();
		return host;
	}

	clod::CLodHostServices MakeBrCLodHostServices(org::modules::IModuleHost* host) {
		clod::CLodHostServices services;
		services.moduleHost = host ? host : &BrDefaultModuleHost();
		// The renderer's frame source is process-wide and never destroyed: the pointer owns nothing.
		services.frameSource = std::shared_ptr<const clod::ICLodFrameSource>(std::shared_ptr<const void>{}, &DefaultBrCLodFrameSource());
		services.taskRunner = MakeBrCLodTaskRunner();
		services.device = [] { return DeviceManager::GetInstance().GetDevice(); };
		services.publishedState = MakeBrCLodPublishedState();
		services.shadingDefines = BrShadingDefines;
		// Built on the ECS world, so it needs the render thread.
		services.movedShadowCasters = [] { return std::make_shared<BrCLodInstanceChanges>(nullptr); };
		return services;
	}

	void SetCLodModuleHost(org::modules::IModuleHost* host) {
		std::lock_guard lock(g_installMutex);
		clod::InstallCLodHostServices(MakeBrCLodHostServices(host));
	}

	void EnsureBrCLodHostServices() {
		std::lock_guard lock(g_installMutex);
		if (!clod::CLodHostServicesInstalled()) clod::InstallCLodHostServices(MakeBrCLodHostServices(nullptr));
	}

	void CLodDrawDebugPanels(const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel) {
		if (!drawPanel) return;
		// BasicRenderer's host keeps module panels for the application's menu, which is this renderer's menu.
		if (const auto* host = dynamic_cast<const br::BrModuleHost*>(CLodModuleHost())) {
			host->DrawDebugPanels(drawPanel);
			return;
		}
		// A host without a panel service: CLod keeps its own.
		if (const auto* own = dynamic_cast<const modules::DefaultDebugPanelService*>(&CLodDebugPanelService())) own->DrawPanels(drawPanel);
	}

} // namespace br::render
