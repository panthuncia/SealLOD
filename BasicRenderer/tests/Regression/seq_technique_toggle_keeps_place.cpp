// Switching a technique off and on again in raster gives back the recipe there was: the technique is in it, before the
// technique that reads what it writes. Recipe order is pass order (Renderer::DeclareFramePasses).
// Argument: ao, lightgrid or rvt.
#include "seq_renderer_settings.h"

#include <string_view>

namespace {
using br::pipeline::TechniqueId;
struct Case { std::string_view argument; const char* setting; TechniqueId technique, reader; const char* bug; };
constexpr Case kCases[] = {
	{ "ao", "enableGTAO", TechniqueId::Gtao, TechniqueId::PrimaryLighting, "seq-1a" },
	{ "lightgrid", "enableClusteredLighting", TechniqueId::ClusteredLighting, TechniqueId::PrimaryLighting, "seq-1b" },
	{ "rvt", "enableTerrainRvt", TechniqueId::TerrainRvt, TechniqueId::MaterialEvaluation, "seq-1c" },
};

int Test(const Case& test) {
	auto& renderer = seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
	const auto before = seq::NextRecipe(renderer);
	const int place = seq::PlaceOf(before, test.technique);
	if (!seq::Control(before.Validate().valid, "the starting recipe is valid")
		|| !seq::Control(seq::Get<bool>(test.setting) && place >= 0 && place < seq::PlaceOf(before, test.reader), "it starts on, before its reader"))
		return seq::kBroken;

	seq::Set<bool>(test.setting, false);
	if (!seq::Control(seq::PlaceOf(seq::NextRecipe(renderer), test.technique) < 0, "switching it off takes it out")) return seq::kBroken;

	seq::Set<bool>(test.setting, true);
	const auto after = seq::NextRecipe(renderer);
	const int placeAfter = seq::PlaceOf(after, test.technique), reader = seq::PlaceOf(after, test.reader);
	if (!seq::Control(reader >= 0, "its reader is still in the recipe")) return seq::kBroken;
	if (placeAfter < 0) {
		std::printf("BUG %s: expected %s to put its technique back, got a recipe without it (the setting reads %s)\n", test.bug, test.setting,
			seq::Get<bool>(test.setting) ? "on" : "off");
		return seq::kBug;
	}
	if (placeAfter > reader) {
		std::printf("BUG %s: expected the technique of %s before its reader (place %d), got place %d\n", test.bug, test.setting, reader, placeAfter);
		return seq::kBug;
	}
	const auto same = [](const auto& a, const auto& b) { return a.id == b.id; };
	if (!after.Validate().valid || !std::ranges::equal(before.Techniques(), after.Techniques(), same)) {
		std::printf("BUG %s: expected the techniques in the order they started in, got another recipe\n", test.bug);
		return seq::kBug;
	}
	return seq::kPass;
}
}

int main(int argc, char** argv) {
	return seq::Finish([&] {
		for (const auto& test : kCases)
			if (argc > 1 && test.argument == argv[1]) return Test(test);
		seq::Control(false, "argument: ao, lightgrid or rvt");
		return seq::kBroken;
	});
}
