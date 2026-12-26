// Settings that edit the pipeline recipe, changed in awkward orders. Argument:
// refused: a value whose recipe is not valid goes back to the recipe's, in raster and while path tracing.
// order: two changes of one frame that are only valid together hold in either order.
// reyes: the Reyes switch, changed while path tracing, holds when raster is back.
// path_tracing_again: path tracing asked for again while raster is being built can still be left.
#include "seq_renderer_settings.h"

#include <string_view>

namespace {
using br::pipeline::TechniqueId;

bool Has(const Renderer& renderer, TechniqueId id) { return seq::PlaceOf(seq::NextRecipe(renderer), id) >= 0; }

int Bug(const char* expected) {
	std::printf("BUG seq-sequences: expected %s\n", expected);
	return seq::kBug;
}

Renderer& StochasticRaster() {
	auto recipe = br::pipeline::MakeSarpPipeline();
	recipe.Add<br::pipeline::StochasticDirectLightingTechnique>();
	return seq::MakeRenderer(std::move(recipe));
}

// Stochastic lighting needs the light grid, so the grid cannot be switched off alone.
int Refused(bool pathTraced) {
	auto& renderer = StochasticRaster();
	if (!seq::Control(Has(renderer, TechniqueId::StochasticDirectLighting) && Has(renderer, TechniqueId::ClusteredLighting), "stochastic lighting is on"))
		return seq::kBroken;
	if (pathTraced) seq::SwitchToPathTracing(renderer);
	if (!seq::Control(Has(renderer, TechniqueId::PathTracing) == pathTraced, "it renders in the mode asked for")) return seq::kBroken;
	seq::Set<bool>("enableClusteredLighting", false);
	seq::StartNextFrame(renderer);
	if (!seq::Get<bool>("enableClusteredLighting")) return Bug("the refused enableClusteredLighting to read true again");
	if (pathTraced) seq::Set<bool>("enablePathTracing", false);
	if (!Has(renderer, TechniqueId::ClusteredLighting)) return Bug("the recipe to keep the light grid");
	return seq::kPass;
}

int Order(bool gridFirst) {
	auto& renderer = StochasticRaster();
	if (!seq::Control(Has(renderer, TechniqueId::StochasticDirectLighting), "stochastic lighting is on")) return seq::kBroken;
	seq::Set<bool>(gridFirst ? "enableClusteredLighting" : "enableStochasticLighting", false);
	seq::Set<bool>(gridFirst ? "enableStochasticLighting" : "enableClusteredLighting", false);
	seq::StartNextFrame(renderer);
	if (Has(renderer, TechniqueId::ClusteredLighting) || Has(renderer, TechniqueId::StochasticDirectLighting)) return Bug("both off");
	if (seq::Get<bool>("enableClusteredLighting") || seq::Get<bool>("enableStochasticLighting")) return Bug("both settings to read false");
	return seq::kPass;
}

int Reyes() {
	auto& renderer = seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
	const auto disabled = [&] {
		return seq::NextRecipe(renderer).Options<br::pipeline::ClusterLodTechnique>().reyes == br::pipeline::ReyesMode::Disabled;
	};
	if (!seq::Control(!disabled(), "raster starts with Reyes")) return seq::kBroken;
	seq::SwitchToPathTracing(renderer);
	seq::Set<bool>("clodDisableReyesRasterization", true);
	seq::Set<bool>("enablePathTracing", false);
	return disabled() ? seq::kPass : Bug("raster without Reyes");
}

int PathTracingAgain() {
	auto& renderer = seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
	const auto raster = renderer.GetPipelineRecipe();
	seq::SwitchToPathTracing(renderer);
	// Raster was asked for and its graph attaches, but path tracing has been asked for again meanwhile.
	renderer.*Access(seq::RecipeTag{}) = raster;
	(renderer.*Access(seq::ConfirmTag{}))();
	renderer.*Access(seq::RecipeTag{}) = br::pipeline::MakePathTracedRecipe(raster);
	seq::Set<bool>("enablePathTracing", false);
	return Has(renderer, TechniqueId::PathTracing) ? Bug("raster, got the path-traced recipe") : seq::kPass;
}
}

int main(int argc, char** argv) {
	return seq::Finish([&] {
		const std::string_view test = argc > 1 ? argv[1] : "";
		if (test == "refused") return Refused(false);
		if (test == "refused_path_tracing") return Refused(true);
		if (test == "order") return Order(true);
		if (test == "order_reversed") return Order(false);
		if (test == "reyes") return Reyes();
		if (test == "path_tracing_again") return PathTracingAgain();
		seq::Control(false, "argument: refused, refused_path_tracing, order, order_reversed, reyes or path_tracing_again");
		return seq::kBroken;
	});
}
