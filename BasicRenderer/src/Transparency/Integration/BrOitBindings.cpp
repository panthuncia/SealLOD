#include "Transparency/Integration/BrOitBindings.h"

#include <string>

#include "BuiltinResources.h"
#include "BasicRenderer/Extensions/Transparency/OitResourceNames.h"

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

} // namespace br::render
