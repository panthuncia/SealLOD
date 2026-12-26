#pragma once
// A Renderer with its settings and their observers, and no device, window or graph: enough to drive the settings that edit the
// pipeline recipe (Renderer::SetSettings) and read the recipe the next frame build would be made from.
#include <BasicRenderer/Renderer.h>

#include "Runtime/Settings/SettingsManager.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>

namespace seq {
inline constexpr int kPass = 0, kBug = 1, kBroken = 2;

inline bool Control(bool holds, const char* what) {
	std::printf(holds ? "CONTROL ok: %s\n" : "CONTROL BROKEN: %s\n", what);
	return holds;
}

// Runs the test and leaves without the static destructors: the renderer never started, so there is nothing to shut down.
inline int Finish(const std::function<int()>& test) {
	int result = kBroken;
	try {
		result = test();
		if (result == kPass) std::printf("PASS\n");
	} catch (const std::exception& error) {
		std::printf("CONTROL BROKEN: exception: %s\n", error.what());
	} catch (...) {
		std::printf("CONTROL BROKEN: unknown exception\n");
	}
	std::fflush(stdout);
	std::fflush(stderr);
	std::_Exit(result);
}

// The renderer's private members the tests need. Access is not checked in an explicit instantiation's arguments.
struct SetSettingsTag { using Type = void (Renderer::*)(); friend Type Access(SetSettingsTag); };
struct SyncTag { using Type = void (Renderer::*)(); friend Type Access(SyncTag); };
struct NextRecipeTag { using Type = br::pipeline::PipelineRecipe (Renderer::*)() const; friend Type Access(NextRecipeTag); };
struct ChangeEpochsTag {
	using Type = uint32_t (*)(const br::pipeline::PipelineRecipe&, const br::pipeline::PipelineRecipe&);
	friend Type Access(ChangeEpochsTag);
};
struct RecipeTag { using Type = br::pipeline::PipelineRecipe Renderer::*; friend Type Access(RecipeTag); };
struct RasterRecipeTag { using Type = std::optional<br::pipeline::PipelineRecipe> Renderer::*; friend Type Access(RasterRecipeTag); };
struct PathTracingTag { using Type = bool Renderer::*; friend Type Access(PathTracingTag); };
struct DeferredTag { using Type = DeferredFunctions Renderer::*; friend Type Access(DeferredTag); };
struct ConfirmTag { using Type = void (Renderer::*)(); friend Type Access(ConfirmTag); };
struct GtaoTag { using Type = bool Renderer::*; friend Type Access(GtaoTag); };
struct ClusteredTag { using Type = bool Renderer::*; friend Type Access(ClusteredTag); };
struct BloomTag { using Type = bool Renderer::*; friend Type Access(BloomTag); };

template<typename Tag, typename Tag::Type Member>
struct Expose { friend typename Tag::Type Access(Tag) { return Member; } };
template struct Expose<SetSettingsTag, &Renderer::SetSettings>;
template struct Expose<SyncTag, &Renderer::SyncPipelineTopologySettings>;
template struct Expose<NextRecipeTag, &Renderer::GetPipelineRecipeForMutation>;
template struct Expose<ChangeEpochsTag, &Renderer::RecipeChangeHostEpochs>;
template struct Expose<RecipeTag, &Renderer::m_pipelineRecipe>;
template struct Expose<RasterRecipeTag, &Renderer::m_rasterRecipeBeforePathTracing>;
template struct Expose<PathTracingTag, &Renderer::m_pathTracing>;
template struct Expose<DeferredTag, &Renderer::m_preFrameDeferredFunctions>;
template struct Expose<ConfirmTag, &Renderer::ConfirmPipelineReplacement>;
template struct Expose<GtaoTag, &Renderer::m_gtaoEnabled>;
template struct Expose<ClusteredTag, &Renderer::m_clusteredLighting>;
template struct Expose<BloomTag, &Renderer::m_bloom>;

inline br::pipeline::PipelineRecipe NextRecipe(const Renderer& renderer) { return (renderer.*Access(NextRecipeTag{}))(); }

template<typename T>
void Set(const char* name, T value) { SettingsManager::GetInstance().getSettingSetter<T>(name)(value); }
template<typename T>
T Get(const char* name) { return SettingsManager::GetInstance().getSettingGetter<T>(name)(); }

// Renderer::Initialize up to and including SetSettings, without what needs a device. Raster, whatever the environment says.
// Never destroyed (Finish).
inline Renderer& MakeRenderer(br::pipeline::PipelineRecipe recipe) {
	_putenv_s("SARP_RT_PATH_TRACING", "0");
	auto& settings = SettingsManager::GetInstance();
	settings.registerSetting<uint8_t>("numFramesInFlight", uint8_t{ 2 });
	settings.registerSetting<rhi::Backend>("rhiBackend", rhi::Backend::D3D12);
	settings.registerSetting<DirectX::XMUINT2>("renderResolution", { 1280u, 720u });
	settings.registerSetting<DirectX::XMUINT2>("outputResolution", { 1280u, 720u });
	settings.registerSetting<WindowResolutionPreset>(WindowResolutionPresetSettingName, WindowResolutionPreset{});
	settings.registerSetting<UpscalingMode>("upscalingMode", UpscalingMode::None);
	settings.registerSetting<UpscaleQualityMode>("upscalingQualityMode", UpscaleQualityMode::DLAA);
	settings.registerSetting<bool>("enableDilatedMotionVectors", true);
	settings.registerSetting<bool>("enableStreamline", false);
	settings.registerSetting<bool>("enableDirectStorage", false);
	settings.registerSetting<bool>("enableReShape", false);
	settings.registerSetting<bool>("reshapeSynchronousRecording", false);
	settings.registerSetting<bool>("reshapeTexelAddressing", true);
	settings.registerSetting<uint64_t>("reshapeGlobalFeatureMask", 0ull);
	settings.registerSetting<bool>("renderGraphBatchTraceEnabled", false);

	auto* renderer = new Renderer();
	renderer->*Access(GtaoTag{}) = recipe.Contains<br::pipeline::GtaoTechnique>();
	renderer->*Access(ClusteredTag{}) = recipe.Contains<br::pipeline::ClusteredLightingTechnique>();
	renderer->*Access(BloomTag{}) = recipe.Contains<br::pipeline::BloomTechnique>();
	renderer->*Access(RecipeTag{}) = std::move(recipe);
	(renderer->*Access(SetSettingsTag{}))();
	return *renderer;
}

// What the next frame does before it applies a replacement.
inline void StartNextFrame(Renderer& renderer) { (renderer.*Access(DeferredTag{})).flush(); }

// The state after path tracing replaced the raster recipe and its graph attached: what SetSettings leaves on a device that
// can path trace.
inline void SwitchToPathTracing(Renderer& renderer) {
	const auto raster = renderer.GetPipelineRecipe();
	renderer.*Access(RasterRecipeTag{}) = raster;
	renderer.*Access(RecipeTag{}) = br::pipeline::MakePathTracedRecipe(raster);
	renderer.*Access(PathTracingTag{}) = true;
	Set<bool>("enablePathTracing", true);
	(renderer.*Access(SyncTag{}))();
}

// The place of a technique in the recipe, which is the order its passes are declared in; -1 without it.
inline int PlaceOf(const br::pipeline::PipelineRecipe& recipe, br::pipeline::TechniqueId id) {
	const auto& techniques = recipe.Techniques();
	const auto found = std::find_if(techniques.begin(), techniques.end(), [id](const auto& entry) { return entry.id == id; });
	return found == techniques.end() ? -1 : static_cast<int>(found - techniques.begin());
}
}
