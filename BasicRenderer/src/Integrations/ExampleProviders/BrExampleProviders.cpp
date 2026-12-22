#include "Integrations/ExampleProviders/BrExampleProviders.h"

#include <atomic>
#include <mutex>
#include <string_view>
#include <utility>

#include <BasicRenderer/Extensions/FrameEpochs.h>
#include <BasicRenderer/Extensions/ShaderCompilationTypes.h>
#include <BasicRenderer/Pipeline/PipelineRecipe.h>
#include <ORGClusterLOD/Runtime/CLodAnchors.h>
#include <ExampleMaterialProviders/ExampleProviders.h>
#include <ORGMaterials/ProviderLibrary.h>

#include "Integrations/Materials/Programs/BrProviderResources.h"

#include <spdlog/spdlog.h>

namespace br::example_providers {

	namespace {
		std::atomic<bool> g_registered{ false };
	}

	void RegisterBrExampleProvidersShaderRoot(const std::filesystem::path& shaderDirectory) {
		br::RegisterShaderIncludePrefix(::example_providers::kShaderPrefix, shaderDirectory);
	}

	bool RegisterBrExampleProviders(const std::filesystem::path& shaderDirectory, std::string* error) {
		static std::mutex mutex;
		std::scoped_lock lock(mutex);
		if (g_registered.load()) return true;
		namespace ep = ::example_providers;
		// The view's resources first: a program recompiled by the registration below declares them on its passes.
		br::render::RegisterBrProviderResourceInterface(std::string(ep::kWetnessResources), ep::WetnessInterfaceResources());
		const std::filesystem::path path = shaderDirectory / std::string(ep::kProviderLibrary);
		br::render::EnsureBrProviderLibraryReader(); // the document with MaterialX, else its serialized form
		::org::materials::ProviderLibrary library = ::org::materials::LoadProviderLibrary(path, ep::kShaderPrefix);
		// The ripple's CPU twin, for the reference (the library is data and carries no code).
		for (auto& provider : library.providers) {
			if (provider.name != ep::kRippleProvider) continue;
			provider.cpuTwin = [](std::string_view, const org::materials::graph::SampleInputs& sample, org::materials::graph::Value& out) {
				const org::materials::graph::Value* p = sample.Find("Pworld");
				if (!p) return false;
				double v = 0.0;
				if (!ep::RippleTwin({ p->f[0], p->f[1], p->f[2] }, v)) return false;
				out = org::materials::graph::Value::Float(v);
				return true;
			};
		}
		const auto registered = ::org::materials::Providers().Register(library);
		if (!registered.Ok()) {
			const std::string why = org::materials::graph::FormatDiagnostics(registered.diagnostics);
			spdlog::error("Example providers: the provider library {} does not register:\n{}", path.string(), why);
			if (error) *error = why;
			return false;
		}
		g_registered.store(true);
		spdlog::info("Example providers: provider library {} registered ({} providers)", path.string(), registered.names.size());
		return true;
	}

	bool BrExampleProvidersRegistered() { return g_registered.load(); }

	void AddBrExampleProvidersExtensions(br::pipeline::PipelineRecipe& recipe, org::modules::IModuleHost* host,
		const std::filesystem::path& shaderDirectory) {
		::example_providers::Options options;
		options.host = host;
		options.shaderDirectory = shaderDirectory;
		// Before CLod streaming's frame head, the first CLod pass of the visibility epoch in every build (raster and path traced:
		// the path traced build culls through CLodRayTracing, and has no opaque culling pass to go before).
		options.where = org::ExternalInsertPoint::Before(std::string(org::clod::CLodAnchorPassName(org::clod::kAnchorStreamingBegin)));
		auto pass = options;
		pass.exports = false;
		recipe.AddExtension(std::string(kPassExtensionId), [pass] { return ::example_providers::MakeExtension(pass); }, br::render::kVisibilityEpoch);
		// The exports in every frame graph (no pass): raster's material evaluation reads the view in the visibility epoch, the path
		// tracer in the shading epoch.
		auto exports = options;
		exports.pass = false;
		recipe.AddExtension(std::string(kExportsExtensionId), [exports] { return ::example_providers::MakeExtension(exports); },
			br::render::kNoFrameEpoch);
		recipe.KeepExtensionWhenPathTraced(std::string(kPassExtensionId));
		recipe.KeepExtensionWhenPathTraced(std::string(kExportsExtensionId));
	}

} // namespace br::example_providers
