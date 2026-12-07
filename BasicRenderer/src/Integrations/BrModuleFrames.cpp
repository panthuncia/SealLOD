#include "Integrations/BrModuleFrames.h"

#include <OIT/OitFrame.h>
#include <StochasticLighting/StochasticLighting.h>
#include <Terrain/Terrain.h>
#include <VSM/VsmFrame.h>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "Integrations/CLod/BrCLodFrameSource.h"
#include "Integrations/Stochastic/BrStochastic.h"
#include "Integrations/Terrain/BrTerrain.h"
#include "Integrations/Transparency/BrOitBindings.h"
#include "Integrations/VirtualShadows/BrVsmFrame.h"

namespace br::render {

	org::modules::HostFrames MakeBrModuleFrames(const std::shared_ptr<const UpdateContext>& update) {
		org::modules::HostFrames frames;
		if (!update) return frames;
		const auto clodFrame = MakeBrCLodFrame(update);
		frames.Put<clod::CLodFrame>(clodFrame);
		frames.Put<vsm::Frame>(MakeBrVsmFrame(*clodFrame));
		frames.Put<oit::Frame>(MakeBrOitFrame(*clodFrame));
		frames.Put<stochastic::Frame>(MakeBrStochasticFrame(*update));
		frames.Put<terrain::Frame>(MakeBrTerrainFrame(*update));
		return frames;
	}

} // namespace br::render
