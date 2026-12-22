#include "Integrations/Transparency/BrOitBindings.h"

#include <memory>
#include <string>

#include <ORGClusterLOD/Runtime/CLodFrame.h>
#include <ORGTransparency/OitResourceNames.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"

namespace br::render {

	org::ModuleBindings MakeBrOitBindings() {
		org::ModuleBindings bindings;
		const auto bind = [&](std::string_view logical, std::string_view host) {
			bindings.resources.emplace(std::string(logical), std::string(host));
		};
		bind(org::oit::in::HDRColor, Builtin::Color::HDRColorTarget);
		bind(org::oit::in::DebugTarget, Builtin::DebugVisualization);
		bind(org::oit::in::LinearDepth, Builtin::PrimaryCamera::LinearDepthMap);
		return bindings;
	}

	org::modules::IModuleHost& BrOitModuleHost() {
		if (auto* host = CLodModuleHost()) return *host;
		return BrDefaultModuleHost();
	}

	org::ExternalInsertPoint BrTransparentTailInsertPoint() {
		auto insertPoint = org::ExternalInsertPoint::After("LightCullingPass");
		insertPoint.AlsoAfterIfPresent("Vsm::ClearDirtyBitsPass");
		// D160: the shade refracts through the opaque background, which the last transmission background pass finishes.
		insertPoint.AlsoAfterIfPresent("TransmissionBackgroundDownsamplePass2");
		insertPoint.AlsoBeforeIfPresent("Screen-Space Reflections Pass");
		insertPoint.AlsoBeforeIfPresent("UpscalingPass");
		insertPoint.AlsoBeforeIfPresent("luminanceHistogramPass");
		return insertPoint;
	}

	org::ExternalInsertPoint BrTransparentCompositeInsertPoint() {
		org::ExternalInsertPoint insertPoint;
		// Transparency composites over the lit opaque image, so after the pass that writes it. The other anchors are
		// optional passes that follow deferred shading in some graphs only: with stochastic lighting none of them is in
		// the graph, and the deep visibility resolve ran before deferred shading, which then wrote over it.
		insertPoint.AlsoAfterIfPresent("DeferredShadingPass");
		insertPoint.AlsoAfterIfPresent("Specular IBL & SSR Composite Pass");
		insertPoint.AlsoAfterIfPresent("SkyboxPass");
		insertPoint.AlsoAfterIfPresent("Screen-Space Reflections Pass");
		insertPoint.AlsoBeforeIfPresent("DebugGridPass");
		insertPoint.AlsoBeforeIfPresent("UpscalingPass");
		insertPoint.AlsoBeforeIfPresent("luminanceHistogramPass");
		insertPoint.AlsoBeforeIfPresent("TonemappingPass");
		return insertPoint;
	}

	namespace {

		// BR's debug views (outputType, include/outputTypes.hlsli) that are the transparency module's.
		org::oit::DebugView BrOitDebugView(uint32_t outputType) {
			constexpr uint32_t first = 25u; // OUTPUT_TRANSPARENT_VBOIT_TRANSMITTANCE
			constexpr uint32_t last = 32u;  // OUTPUT_TRANSPARENT_VBOIT_DEPTH_DISTRIBUTION_EXPONENT
			if (outputType < first || outputType > last) return org::oit::DebugView::None;
			return static_cast<org::oit::DebugView>(outputType - first + 1u);
		}

	} // namespace

	std::shared_ptr<const org::oit::Frame> MakeBrOitFrame(const org::clod::CLodFrame& clodFrame) {
		auto frame = std::make_shared<org::oit::Frame>();
		for (const auto& view : clodFrame.views) {
			if (!view.IsPrimary()) continue;
			frame->hasPrimaryCamera = true;
			frame->primaryCamera = view.camera;
			break;
		}
		frame->debugView = BrOitDebugView(clodFrame.debugMode);
		return frame;
	}

} // namespace br::render
