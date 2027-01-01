// A setting that is a technique of the recipe (enableShadows, enableGTAO, ...) asks for a new recipe when it is written. That recipe waits
// for the next frame, or for the build in flight to attach. A build started in between for another reason is made from the old recipe, so its
// passes must read the old value: with shadows just switched on, deferred shading declared the shadow map that this build does not
// make ("No resource provider registered for key: Builtin::Shadows::VsmFrame").
#include "seq_renderer_settings.h"

namespace seq {
struct TakeTag { using Type = void (*)(SettingsSnapshot&, const br::pipeline::PipelineRecipe&); friend Type Access(TakeTag); };
template struct Expose<TakeTag, &Renderer::TakeRecipeSettings>;
}

int main() {
	return seq::Finish([] {
		using namespace seq;
		auto& renderer = MakeRenderer(br::pipeline::MakeSarpPipeline());
		int result = kPass;
		for (const char* name : { "enableShadows", "enableGTAO", "enableBloom" }) {
			const bool before = Get<bool>(name);
			Set<bool>(name, !before);
			if (!Control(Get<bool>(name) != before && renderer.GetPipelineRecipe().Techniques().size() != NextRecipe(renderer).Techniques().size(),
					"the setting changed, and its recipe waits")) return kBroken;
			auto snapshot = SettingsManager::GetInstance().Snapshot();
			Access(TakeTag{})(*snapshot, renderer.GetPipelineRecipe());
			bool read = false;
			{
				SettingsSnapshotScope scope(snapshot);
				read = Get<bool>(name);
			}
			if (read != before) {
				std::printf("BUG: %s: expected the build to read %d, the value of its recipe, got %d\n", name, before, read);
				result = kBug;
			}
			Set<bool>(name, before);
		}
		// While path tracing, a raster setting describes the recipe that comes back, and a build leaves it alone.
		SwitchToPathTracing(renderer);
		const bool live = !Get<bool>("enableShadows");
		Set<bool>("enableShadows", live);
		auto snapshot = SettingsManager::GetInstance().Snapshot();
		Access(TakeTag{})(*snapshot, renderer.GetPipelineRecipe());
		SettingsSnapshotScope scope(snapshot);
		if (Get<bool>("enableShadows") != live) {
			std::printf("BUG: enableShadows: expected the value raster will have, %d, while path tracing\n", live);
			result = kBug;
		}
		return result;
	});
}
