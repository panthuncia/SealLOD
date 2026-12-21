#include "Integrations/ExampleContributor/BrExampleContributor.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

#include <BasicRenderer/Assets/ContributorProgram.h>
#include <BasicRenderer/Extensions/BuiltinResources.h>
#include <BasicRenderer/Extensions/FrameEpochs.h>
#include <BasicRenderer/Pipeline/PipelineRecipe.h>
#include <ExampleContributor/ExampleContributor.h>
#include <ORGMaterials/ContributorProgram.h>
#include <ORGMaterials/Materials.h>
#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>
#include <ORGMaterials/Graph/MaterialLibrary.h>

#include <spdlog/spdlog.h>

namespace br::example_contributor {

	namespace {

		using org::modules::ShaderInterfaceAccess;
		using org::modules::ShaderInterfaceResource;

		ShaderInterfaceResource Resource(std::string_view name, ShaderInterfaceAccess access,
			std::optional<std::pair<uint32_t, uint32_t>> mips = std::nullopt) {
			ShaderInterfaceResource resource;
			resource.name = std::string(name);
			resource.access = access;
			resource.mips = mips;
			return resource;
		}

		std::mutex& VariantsMutex() {
			static std::mutex mutex;
			return mutex;
		}
		std::vector<VariantInfo>& VariantsState() {
			static std::vector<VariantInfo> variants;
			return variants;
		}

		// orgm_openpbr_surface over the vertex colour (the host answers COLOR0 with the sphere's tint).
		org::materials::graph::library::OpenPBRSurfaceArguments VariantArguments(bool coat) {
			org::materials::graph::library::OpenPBRSurfaceArguments a;
			a.name = coat ? "example.contributor.coat" : "example.contributor.plain";
			a.baseColor = { 1.0, 1.0, 1.0 };
			a.vertexColor = true;
			a.metalness = 0.0;
			a.roughness = coat ? 0.6 : 0.5;
			a.diffuseRoughness = 0.0;
			a.dielectricF0 = { 0.04, 0.04, 0.04 };
			if (coat) {
				a.coat = true;
				a.coatWeight = 1.0;
				a.coatRoughness = 0.1;
				a.coatIor = 1.6;
			}
			return a;
		}

	} // namespace

	void RegisterBrExampleContributorShaders(org::modules::IModuleHost& host, const std::filesystem::path& shaderDirectory,
		const std::filesystem::path& hostShaderDirectory) {
		auto* interfaces = host.GetService<org::modules::IShaderInterfaceService>();
		auto* pipelines = host.GetService<org::modules::IModulePipelineService>();
		if (!interfaces || !pipelines) return;
		org::modules::RegisterModuleShaderRoot(*pipelines, ::example_contributor::kShaderPrefix, shaderDirectory);
		org::modules::RegisterModuleShaderRoot(*pipelines, "ExampleContributorHost/", hostShaderDirectory);
		org::modules::ShaderInterface view;
		view.id = std::string(::example_contributor::kViewInterface);
		view.include = std::string(::example_contributor::kViewHostInclude);
		constexpr std::pair<uint32_t, uint32_t> kMip0 = { 0u, 1u };
		view.resources = {
			Resource(Builtin::PerFrameBuffer, ShaderInterfaceAccess::ConstantBuffer),
			Resource(Builtin::CameraBuffer, ShaderInterfaceAccess::ShaderResource),
			Resource(Builtin::PrimaryCamera::LinearDepthMap, ShaderInterfaceAccess::UnorderedAccess, kMip0),
			Resource(Builtin::PrimaryCamera::ProjectedDepthTexture, ShaderInterfaceAccess::UnorderedAccess),
			Resource(Builtin::Surface::DeviceDepth, ShaderInterfaceAccess::UnorderedAccess),
			// The slab tables the program's kernel reads.
			Resource(::org::materials::res::Slab::GgxAlbedo, ShaderInterfaceAccess::ShaderResource),
			Resource(::org::materials::res::Slab::FonAlbedo, ShaderInterfaceAccess::ShaderResource),
			Resource(::org::materials::res::Slab::SpecularMoments, ShaderInterfaceAccess::ShaderResource),
			Resource(::org::materials::res::Slab::FuzzTable, ShaderInterfaceAccess::ShaderResource),
			Resource(::org::materials::res::Slab::DielectricAlbedo, ShaderInterfaceAccess::ShaderResource),
		};
		interfaces->RegisterInterface(std::move(view));
	}

	bool AddBrExampleContributorExtension(br::pipeline::PipelineRecipe& recipe, org::modules::IModuleHost* host, std::string* error) {
		::example_contributor::Options options;
		options.host = host; // the shader roots are RegisterBrExampleContributorShaders'
		// After the frame's material evaluation: the classification reset the record cursor, and the passes that read the
		// surface and the depth come later.
		options.where = org::ExternalInsertPoint::After("EvaluateMaterialGroupsPass");
		// The programs, through the materials module's contributor API with the renderer's host injected. The coat variant stores
		// records (ContributorOptions::records).
		const br::render::ContributorProgramHost programHost = br::render::GetContributorProgramHost();
		std::vector<VariantInfo> infos;
		for (const bool coat : { false, true }) {
			::org::materials::ContributorOptions programOptions = programHost.options;
			programOptions.records = true;
			programOptions.usageName = coat ? "example contributor (coat)" : "example contributor (plain)";
			const ::org::materials::ContributorProgram program = ::org::materials::RegisterContributorProgram(
				org::materials::graph::library::BuildOpenPBRSurface(VariantArguments(coat)), *programHost.providers, programOptions);
			if (!program.ok) {
				const std::string why = std::string(coat ? "coat" : "plain") + ": " + program.error;
				spdlog::error("Example contributor: the {} program does not compile", why);
				if (error) *error = why;
				return false;
			}
			::example_contributor::Variant variant;
			variant.name = coat ? "coat" : "plain";
			variant.defines = program.defines;
			variant.block = program.block;
			for (const auto& define : program.defines) variant.records = variant.records || define.name == L"MATERIALS_CONTRIBUTOR_RECORD_WORDS";
			options.variants.push_back(std::move(variant));
			infos.push_back({ coat ? "coat" : "plain", program.key, program.recordWords, program.closures });
			spdlog::info("Example contributor: {} program {:016x} ({} closures, {} record words, records {})", coat ? "coat" : "plain",
				program.key, program.closures, program.recordWords, options.variants.back().records);
		}
		{
			std::scoped_lock lock(VariantsMutex());
			VariantsState() = std::move(infos);
		}
		recipe.AddExtension(std::string(kExtensionId), [options] { return ::example_contributor::MakeExtension(options); }, br::render::kVisibilityEpoch);
		return true;
	}

	std::vector<VariantInfo> BrExampleContributorVariants() {
		std::scoped_lock lock(VariantsMutex());
		return VariantsState();
	}

} // namespace br::example_contributor
