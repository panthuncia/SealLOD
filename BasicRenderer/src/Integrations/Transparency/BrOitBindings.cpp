#include "Integrations/Transparency/BrOitBindings.h"

#include <string>

#include <CLod/Runtime/CLodFrame.h>
#include <OIT/OitResourceNames.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"

namespace br::render {

	org::ModuleBindings MakeBrOitBindings() {
		org::ModuleBindings bindings;
		const auto bind = [&](std::string_view logical, std::string_view host) {
			bindings.resources.emplace(std::string(logical), std::string(host));
		};
		bind(oit::in::HDRColor, Builtin::Color::HDRColorTarget);
		bind(oit::in::FrameConstants, Builtin::PerFrameBuffer);
		bind(oit::in::Cameras, Builtin::CameraBuffer);
		bind(oit::in::DebugTarget, Builtin::DebugVisualization);
		bind(oit::in::LinearDepth, Builtin::PrimaryCamera::LinearDepthMap);
		return bindings;
	}

	org::modules::IModuleHost& BrOitModuleHost() {
		if (auto* host = CLodModuleHost()) return *host;
		return BrDefaultModuleHost();
	}

	std::optional<oit::ViewDepthRange> BrOitPrimaryViewDepthRange(const org::IHostExecutionData* hostData) {
		const auto frame = ReadCLodFrame(hostData);
		if (!frame) return std::nullopt;
		for (const auto& view : frame->views) {
			if (view.IsPrimary()) return oit::ViewDepthRange{ view.camera.zNear, view.camera.zFar };
		}
		return std::nullopt;
	}

} // namespace br::render
