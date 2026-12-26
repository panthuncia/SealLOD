// A path traced recipe on a device whose ray tracing structures cannot be set up: Renderer::PrepareFrameRayTracing, which runs before each
// graph build reads its inputs, answers that there is no ray tracing and logs "rendering with raster and shadow maps". The recipe the build
// is made from must then be a raster one: the path tracing pass declares CLodRt::Tlas, which is registered only when that answer is yes
// (RendererGraphConstruction.cpp, case ClusterLod), so the build fails, and a first build that fails ends the program (FinishFrameBuild).
// Expected value: the renderer's own log line, and that no recipe the build is made from has a pass whose resources nothing registers.
// CPU only: the renderer has no device here, so it has no ray tracing system and takes the same way out as a failed EnsureInitialized.
// Modelled on tests/Regression/seq_raster_settings_survive_path_tracing.cpp.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include "seq_renderer_settings.h" // tests/Regression: a Renderer with its settings and no window or graph

namespace bruse {

struct PrepareRayTracingTag { using Type = bool (Renderer::*)(); friend Type Access(PrepareRayTracingTag); };
template<typename Tag, typename Tag::Type Member>
struct Expose { friend typename Tag::Type Access(Tag) { return Member; } };
template struct Expose<PrepareRayTracingTag, &Renderer::PrepareFrameRayTracing>;

int Test() {
	using br::pipeline::TechniqueId;
	auto& renderer = seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
	const auto prepare = [&] { return (renderer.*Access(PrepareRayTracingTag{}))(); };

	const bool rasterReady = prepare();
	const auto raster = seq::NextRecipe(renderer);
	if (!seq::Control(!rasterReady && seq::PlaceOf(raster, TechniqueId::PathTracing) < 0 && seq::PlaceOf(raster, TechniqueId::PrimaryLighting) >= 0,
			"without a device the raster recipe stays as it is"))
		return seq::kBroken;

	seq::SwitchToPathTracing(renderer);
	if (!seq::Control(seq::PlaceOf(seq::NextRecipe(renderer), TechniqueId::PathTracing) >= 0, "the renderer path traces")) return seq::kBroken;
	if (!seq::Control(!prepare(), "ray tracing cannot be set up")) return seq::kBroken;

	if (seq::PlaceOf(seq::NextRecipe(renderer), TechniqueId::PathTracing) >= 0) {
		std::printf("BUG bruse-F2: expected a raster recipe once ray tracing cannot be set up, got one with the path tracing technique\n");
		return seq::kBug;
	}
	return seq::kPass;
}

} // namespace bruse

int main() {
	return seq::Finish(&bruse::Test);
}
