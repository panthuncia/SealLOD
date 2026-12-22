#include "Integrations/BrModuleFrames.h"

#include <ORGTransparency/OitFrame.h>
#include <ORGStochasticDI/StochasticLighting.h>
#include <ORGTerrainRVT/Terrain.h>
#include <ORGVirtualShadowMaps/VsmFrame.h>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "Integrations/CLod/BrCLodFrameSource.h"
#include "Integrations/Stochastic/BrStochastic.h"
#include "Integrations/Terrain/BrTerrain.h"
#include "Integrations/Transparency/BrOitBindings.h"
#include "Integrations/VirtualShadows/BrVsmFrame.h"

#include <BasicRenderer/Modules/BrModuleHost.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace br::render {

	namespace {

		// The application's frame makers (br::RegisterModuleFrameMaker), in registration order.
		struct FrameMakers {
			std::mutex mutex;
			std::vector<std::pair<std::uint64_t, std::shared_ptr<const br::ModuleFrameMaker>>> makers;
			std::uint64_t nextId = 1u;
		};

		FrameMakers& Makers() {
			static FrameMakers makers;
			return makers;
		}

	} // namespace

	org::modules::HostFrames MakeBrModuleFrames(const std::shared_ptr<const UpdateContext>& update) {
		org::modules::HostFrames frames;
		if (!update) return frames;
		const auto clodFrame = MakeBrCLodFrame(update);
		frames.Put<org::clod::CLodFrame>(clodFrame);
		frames.Put<org::vsm::Frame>(MakeBrVsmFrame(*clodFrame));
		frames.Put<org::oit::Frame>(MakeBrOitFrame(*clodFrame));
		frames.Put<org::stochasticdi::Frame>(MakeBrStochasticFrame(*update));
		frames.Put<org::terrain::Frame>(MakeBrTerrainFrame(*update));
		std::vector<std::shared_ptr<const br::ModuleFrameMaker>> makers;
		{
			auto& registry = Makers();
			std::lock_guard lock(registry.mutex);
			makers.reserve(registry.makers.size());
			for (const auto& entry : registry.makers) makers.push_back(entry.second);
		}
		for (const auto& make : makers) (*make)(*update, frames);
		return frames;
	}

} // namespace br::render

namespace br {

	org::modules::Registration RegisterModuleFrameMaker(ModuleFrameMaker make) {
		if (!make) return {};
		auto& registry = render::Makers();
		std::uint64_t id = 0u;
		{
			std::lock_guard lock(registry.mutex);
			id = registry.nextId++;
			registry.makers.emplace_back(id, std::make_shared<const ModuleFrameMaker>(std::move(make)));
		}
		return org::modules::Registration([id] {
			auto& registry = render::Makers();
			std::lock_guard lock(registry.mutex);
			std::erase_if(registry.makers, [id](const auto& entry) { return entry.first == id; });
		});
	}

} // namespace br
