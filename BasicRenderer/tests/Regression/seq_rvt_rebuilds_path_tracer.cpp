// Adding the terrain virtual texture to a path-traced recipe rebuilds the graph of the path trace pass too: the pass declares
// the texture's resources, or marks them absent, when it is built (PathTracePass), and lives in the Shading epoch.
#include "seq_renderer_settings.h"

#include "Runtime/GraphIntegration/FrameBuild.h"

namespace {
int Test() {
	const auto change = Access(seq::ChangeEpochsTag{});
	const uint32_t visibility = br::render::HostEpochMaskOf({ br::render::kVisibilityEpoch });
	const uint32_t shading = br::render::HostEpochMaskOf({ br::render::kShadingEpoch });

	const auto with = br::pipeline::MakePathTracedRecipe(br::pipeline::MakeSarpPipeline());
	auto without = with;
	without.Remove<br::pipeline::TerrainRvtTechnique>();
	if (!seq::Control(with.Contains<br::pipeline::TerrainRvtTechnique>() && with.Contains<br::pipeline::PathTracingTechnique>(),
			"the path-traced recipe has the terrain virtual texture")
		|| !seq::Control(with.Validate().valid && without.Validate().valid, "both recipes are valid")
		|| !seq::Control(visibility != shading, "Visibility and Shading are graphs of their own"))
		return seq::kBroken;
	const uint32_t mask = change(without, with);
	if (!seq::Control((mask & visibility) != 0u, "the terrain's own graph is rebuilt")) return seq::kBroken;
	if ((mask & shading) == 0u) {
		std::printf("BUG seq-3: expected the rebuild to include Shading (mask 0x%X), got 0x%X\n", shading, mask);
		return seq::kBug;
	}
	if ((change(with, without) & shading) == 0u) {
		std::printf("BUG seq-3: expected removing it to rebuild Shading too, got 0x%X\n", change(with, without));
		return seq::kBug;
	}
	return seq::kPass;
}
}

int main() { return seq::Finish(Test); }
