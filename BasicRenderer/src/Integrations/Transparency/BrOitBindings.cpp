#include "Integrations/Transparency/BrOitBindings.h"

#include <memory>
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
		bind(oit::in::DebugTarget, Builtin::DebugVisualization);
		bind(oit::in::LinearDepth, Builtin::PrimaryCamera::LinearDepthMap);
		return bindings;
	}

	org::modules::IModuleHost& BrOitModuleHost() {
		if (auto* host = CLodModuleHost()) return *host;
		return BrDefaultModuleHost();
	}

	namespace {

		// BR's debug views (outputType, include/outputTypes.hlsli) that are the transparency module's.
		oit::DebugView BrOitDebugView(uint32_t outputType) {
			constexpr uint32_t first = 25u; // OUTPUT_TRANSPARENT_VBOIT_TRANSMITTANCE
			constexpr uint32_t last = 32u;  // OUTPUT_TRANSPARENT_VBOIT_DEPTH_DISTRIBUTION_EXPONENT
			if (outputType < first || outputType > last) return oit::DebugView::None;
			return static_cast<oit::DebugView>(outputType - first + 1u);
		}

		class BrOitFrameSource final : public oit::IFrameSource {
		public:
			std::shared_ptr<const oit::Frame> ReadFrame(const org::IHostExecutionData* hostData) const override {
				const auto clodFrame = ReadCLodFrame(hostData);
				if (!clodFrame) return nullptr;
				auto frame = std::make_shared<oit::Frame>();
				for (const auto& view : clodFrame->views) {
					if (!view.IsPrimary()) continue;
					frame->hasPrimaryCamera = true;
					frame->primaryCamera = view.camera;
					break;
				}
				frame->debugView = BrOitDebugView(clodFrame->debugMode);
				return frame;
			}
		};

	} // namespace

	std::shared_ptr<const oit::IFrameSource> MakeBrOitFrameSource() {
		static const auto source = std::make_shared<const BrOitFrameSource>();
		return source;
	}

} // namespace br::render
