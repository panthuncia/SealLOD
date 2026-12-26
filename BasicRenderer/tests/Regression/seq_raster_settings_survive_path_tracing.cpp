// A technique switched off while path tracing is on, or in the frame that leaves it, is still off when raster is back.
// Argument: bloom, ao, lightgrid or rvt (set while path tracing), or ao_same_frame (set right after leaving it).
#include "seq_renderer_settings.h"

#include <string_view>

namespace {
using br::pipeline::TechniqueId;
struct Case { std::string_view argument; const char* setting; TechniqueId technique; bool afterLeaving; };
constexpr Case kCases[] = {
	{ "bloom", "enableBloom", TechniqueId::Bloom, false },
	{ "ao", "enableGTAO", TechniqueId::Gtao, false },
	{ "lightgrid", "enableClusteredLighting", TechniqueId::ClusteredLighting, false },
	{ "rvt", "enableTerrainRvt", TechniqueId::TerrainRvt, false },
	{ "ao_same_frame", "enableGTAO", TechniqueId::Gtao, true },
};

int Test(const Case& test) {
	auto& renderer = seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
	if (!seq::Control(seq::Get<bool>(test.setting) && seq::Get<bool>("enableShadows"), "the setting and shadows start on")) return seq::kBroken;
	seq::SwitchToPathTracing(renderer);
	if (!seq::Control(seq::PlaceOf(seq::NextRecipe(renderer), TechniqueId::PathTracing) >= 0, "the renderer path traces")) return seq::kBroken;

	// Shadows, set the same way, are the control: their observer edits the raster recipe that waits.
	seq::Set<bool>("enableShadows", false);
	if (!test.afterLeaving) seq::Set<bool>(test.setting, false);
	seq::Set<bool>("enablePathTracing", false);
	if (test.afterLeaving) seq::Set<bool>(test.setting, false);

	const auto raster = seq::NextRecipe(renderer);
	if (!seq::Control(seq::PlaceOf(raster, TechniqueId::PathTracing) < 0 && seq::PlaceOf(raster, TechniqueId::PrimaryLighting) >= 0, "the next recipe is raster")
		|| !seq::Control(seq::PlaceOf(raster, TechniqueId::ClusterLodShadow) < 0, "shadows stay off"))
		return seq::kBroken;
	if (seq::PlaceOf(raster, test.technique) >= 0) {
		std::printf("BUG seq-2: expected raster without the technique of %s, which was set to false, got a recipe with it\n", test.setting);
		return seq::kBug;
	}
	if (seq::Get<bool>(test.setting)) {
		std::printf("BUG seq-2: expected %s to read false, got true\n", test.setting);
		return seq::kBug;
	}
	return seq::kPass;
}
}

int main(int argc, char** argv) {
	return seq::Finish([&] {
		for (const auto& test : kCases)
			if (argc > 1 && test.argument == argv[1]) return Test(test);
		seq::Control(false, "argument: bloom, ao, lightgrid, rvt or ao_same_frame");
		return seq::kBroken;
	});
}
