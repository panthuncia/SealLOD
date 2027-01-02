#include <BasicRenderer/Assets/ShaderArtifactCompilation.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_set>

#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Assets/MaterialDescription.h>
#include <ORGMaterials/ProgramWarmCache.h>
#include <ORGMaterials/Graph/MaterialHlsl.h>
#include <ORGModuleServices/PathText.h>
#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Slab/SlabTables.h>

#include "Assets/Import/GlTF/GlTFLoader.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include <BasicRenderer/Pipeline/RasterBucketFlags.h>
#include "Pipeline/ShaderCompilation/CompileCostReport.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Pipeline/ShaderVariantRequestService.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodRasterPipelines.h"
#include <ORGClusterLOD/Runtime/CLodDisplacementVariants.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "Integrations/Terrain/BrTerrain.h"
#include "Lighting/PathTracing/PathTracePrograms.h"
#include "Camera/Lens/LensManager.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <spdlog/spdlog.h>

namespace {

// A CLod pipeline description's shaders and defines, compiled as its pipeline compiles them. The defines point into desc.
template<class Desc>
void PrecompileDescription(const Desc& desc, ShaderInfoBundle& info)
{
	for (const auto& define : desc.defines) info.defines.push_back({ define.name.c_str(), define.value.c_str() });
	br::assets::PrecompileShaderBundleArtifact(info);
}

ShaderInfo ToShaderInfo(const org::modules::PipelineShaderSource& source)
{
	return ShaderInfo(source.path, source.entry, source.target);
}

// A compute pipeline description's shader, compiled as the pipeline library compiles it: a target the description leaves empty is
// the library's default (PipelineLibrary.cpp), so the store keys match. False (logged) when it does not compile.
template<class Desc>
bool TryPrecompileComputePipeline(const Desc& desc)
{
	ShaderInfoBundle info;
	info.computeShader = ShaderInfo(desc.shader.path, desc.shader.entry, desc.shader.target.empty() ? L"cs_6_6" : desc.shader.target);
	try {
		PrecompileDescription(desc, info);
		return true;
	} catch (const std::exception& error) {
		spdlog::error("Shader preprocess: pipeline {} does not compile: {}", desc.name, error.what());
		return false;
	}
}

} // namespace

void br::assets::RegisterHeadlessStaticImportSettings()
{
	auto& settings = SettingsManager::GetInstance();
	const auto clipmapCount = static_cast<std::uint8_t>(org::vsm::VsmDefaultClipmapCount);
	settings.registerSetting<std::uint8_t>("numDirectionalLightCascades", clipmapCount);
	settings.registerSetting<std::vector<float>>(
		"directionalLightCascadeSplits",
		std::vector<float>(clipmapCount, 1.0f));
	settings.registerSetting<float>("directionalShadowSceneExtent", 0.0f);
	settings.registerSetting<org::clod::CLodSoftwareRasterMode>(
		org::clod::CLodSoftwareRasterModeSettingName, org::clod::CLodSoftwareRasterMode::Compute);
	settings.registerSetting<org::clod::CLodVSMRasterMode>(
		org::clod::CLodVSMRasterModeSettingName, org::clod::CLodVSMRasterMode::Standard);
	settings.registerSetting<org::clod::CLodTransparencyMode>(
		org::clod::CLodTransparencyModeSettingName, org::clod::CLodTransparencyMode::Disabled);
	settings.registerSetting<bool>(org::clod::CLodDisableReyesRasterizationSettingName, false);
}

void br::assets::InitializeShaderArtifactCompiler()
{
	PSOManager::GetInstance().initializeShaderCompiler();
	// CLod's raster pipeline descriptions read its host services, which a headless compiler (the preprocessor) never had
	// installed by a renderer.
	br::render::EnsureBrCLodHostServices();
}

void br::assets::PrecompileShaderArtifact(const ShaderVariantRequest& request)
{
	const ShaderVariantRequest normalized = NormalizeShaderVariantRequest(request);
	if (normalized.kind == ShaderVariantKind::MaterialEvaluation) {
		// The materials module's evaluation program for the key, with BasicRenderer's defines (BrMaterialEvaluation.h).
		const auto key = normalized.materialBinKey;
		const auto desc = ::org::materials::evaluation::ProgramPipelineDesc(key, br::render::BrMaterialEvaluationProgramDefines(key));
		ShaderInfoBundle info;
		info.computeShader = ToShaderInfo(desc.shader);
		PrecompileDescription(desc, info);
		return;
	}
	// CLod's variants, from the descriptions its passes request (AVBOIT shading for host flags 0).
	ShaderInfoBundle info;
	if (normalized.kind == ShaderVariantKind::ClusterLODSoftwareRaster) {
		const auto desc = org::clod::CLodSoftwareRasterPipelineDesc(normalized.materialRasterFlags, normalized.rasterOutputKind);
		info.computeShader = ToShaderInfo(desc.shader);
		PrecompileDescription(desc, info);
		return;
	}
	const auto outputKind = ShaderVariantRasterOutputKind(normalized.kind);
	if (!outputKind) return;
	const auto desc = org::clod::CLodHardwareRasterPipelineDesc(*outputKind, normalized.materialRasterFlags, normalized.wireframe,
		normalized.singleView);
	if (desc.mesh) info.meshShader = ToShaderInfo(*desc.mesh);
	if (desc.pixel) info.pixelShader = ToShaderInfo(*desc.pixel);
	PrecompileDescription(desc, info);
}

void br::assets::PrecompileShaderBundleArtifact(const ShaderInfoBundle& shaderInfoBundle)
{
	PSOManager::GetInstance().PrecompileShaderBundleArtifact(shaderInfoBundle);
}

std::size_t br::assets::PrecompileComputePipelines(std::span<const org::modules::ComputePipelineDesc> pipelines)
{
	InitializeShaderArtifactCompiler();
	std::atomic<std::size_t> failed{ 0 };
	TaskSchedulerManager::GetInstance().ParallelFor("br::assets::PrecompileComputePipelines", pipelines.size(), [&](std::size_t index) {
		if (!TryPrecompileComputePipeline(pipelines[index])) failed.fetch_add(1, std::memory_order_relaxed);
	});
	return failed.load();
}

namespace {

std::optional<org::materials::graph::CompileOptions> ProgramOptionsNamed(const std::string& name);

// Which program files the replay below compiles: the archive's and the usage files' programs, identified without a shader compiler
// (D216). Programs only the content of this run gives are not known yet; RecompileRecordedPasses compiles their skipped lines.
::org::materials::KnownProgramFiles JudgeRecordedPrograms()
{
	::org::materials::WarmCacheHost host;
	host.options = ProgramOptionsNamed;
	host.registries.push_back(br::render::ContentProgramProviders());
	if (const auto* proxy = br::render::BrMaterialProxyProgram()) host.proxy = &proxy->source;
	host.parallelFor = [](std::size_t count, const std::function<void(std::size_t)>& body) {
		TaskSchedulerManager::GetInstance().ParallelFor("br::assets::PrecompileRecordedShaderArtifacts::Programs", count, body);
	};
	return ::org::materials::JudgeKnownPrograms(br::render::BrMaterialProgramSources(), host);
}

} // namespace

br::assets::RecordedShaderArtifacts br::assets::PrecompileRecordedShaderArtifacts()
{
	RecordedShaderArtifacts result;
	// Program bundles name generated files that the runtime which recorded them wrote under its own folder; the archive beside
	// the manifest brings them here first (BrMaterialPrograms.h).
	result.restoredProgramSources = br::render::RestoreArchivedMaterialProgramSources();
	const auto known = JudgeRecordedPrograms();
	if (!known.unjudged.empty()) spdlog::info("Compile manifest replay: every recorded program is taken as current: {}", known.unjudged);
	const auto replay = PSOManager::GetInstance().PrecompileRecordedShaderBundles();
	result.resolved = replay.resolved;
	result.skippedPrograms = replay.unwanted;
	result.sourceNotArchived = replay.sourceMissing;
	result.failed = replay.failed;

	// The switchable variants (the header). Global PSO flags: image-based lighting, clustered lighting, reflections, any set.
	const auto flagSets = br::render::BrSwitchableHostPipelineFlagSets();
	struct Switchable {
		std::wstring path, entry, target;
		std::vector<std::pair<std::wstring, std::wstring>> defines;
	};
	std::vector<Switchable> list;
	InitializeShaderArtifactCompiler();
	auto& pso = PSOManager::GetInstance();
	for (const UINT flags : flagSets) {
		for (uint32_t mode = 0; mode < 3u; ++mode) { // ShadowingMode: None, VirtualShadowMaps, StochasticRayTraced
			for (uint32_t variant = 0; variant < PSOManager::kDeferredVariantCount; ++variant) {
				if (!PSOManager::HasDeferredVariant(mode, variant)) continue;
				const auto desc = pso.DeferredPipelineDesc(flags, mode, variant);
				Switchable entry{ desc.shader.path, desc.shader.entry, desc.shader.target, {} };
				for (const auto& define : desc.defines) entry.defines.emplace_back(define.name, define.value);
				list.push_back(std::move(entry));
			}
		}
	}
	for (const UINT flags : flagSets) {
		const auto desc = org::clod::CLodDeepVisibilityResolvePipelineDesc(flags);
		Switchable entry{ desc.shader.path, desc.shader.entry, desc.shader.target, {} };
		for (const auto& define : desc.defines) entry.defines.emplace_back(define.name, define.value);
		list.push_back(std::move(entry));
	}
	// The texture jobs' block compressors: a launch that builds a missing cache (the prefiltered environment's BC6H) must
	// not compile its compressor on first use, and a store without a recorded run never saw them.
	for (const bool bc6h : { false, true }) {
		const auto desc = br::render::TextureBlockCompressionPipeline(bc6h);
		Switchable entry{ desc.shader.path, desc.shader.entry, desc.shader.target, {} };
		for (const auto& define : desc.defines) entry.defines.emplace_back(define.name, define.value);
		list.push_back(std::move(entry));
	}
	std::atomic<std::size_t> failed{ 0 };
	TaskSchedulerManager::GetInstance().ParallelFor("br::assets::PrecompileRecordedShaderArtifacts::Switchable", list.size(),
		[&](std::size_t index) {
			const Switchable& entry = list[index];
			// The library's default compute target when a description names none (PipelineLibrary.cpp), so the keys match.
			ShaderInfoBundle info;
			info.computeShader = ShaderInfo(entry.path, entry.entry, entry.target.empty() ? L"cs_6_6" : entry.target);
			for (const auto& [name, value] : entry.defines) info.defines.push_back({ name.c_str(), value.c_str() });
			try {
				br::assets::PrecompileShaderBundleArtifact(info);
			} catch (const std::exception& error) {
				failed.fetch_add(1, std::memory_order_relaxed);
				spdlog::warn("Switchable shader variant {} did not compile: {}", index, error.what());
			}
		});
	result.switchableVariants = list.size();
	result.switchableFailed = failed.load();
	return result;
}

std::string br::assets::BuildRecordedPipelines()
{
	// Pipelines under this size take the driver a fraction of a second.
	constexpr std::size_t kMinimumBytecode = 32u * 1024u;
	constexpr std::chrono::seconds kBudget{ 120 };
	const auto start = std::chrono::steady_clock::now();
	const char* enabled = std::getenv("BR_PREPROCESS_PIPELINES");
	auto& devices = DeviceManager::GetInstance();
	const bool ownDevice = devices.GetBackend() == rhi::Backend::Null;
	std::string line;
	if (enabled && enabled[0] == '0') {
		line = "GPU pipelines not built ahead: BR_PREPROCESS_PIPELINES=0";
	} else {
		try {
			if (ownDevice) {
				auto& settings = SettingsManager::GetInstance();
				settings.registerSetting<uint8_t>("numFramesInFlight", 3);
				settings.registerSetting<rhi::Backend>("rhiBackend", rhi::Backend::D3D12);
				settings.registerSetting<bool>("enableStreamline", false);
				devices.Initialize();
				if (devices.GetBackend() == rhi::Backend::D3D12) PSOManager::GetInstance().initialize();
			}
			if (devices.GetBackend() != rhi::Backend::D3D12) {
				line = "GPU pipelines not built ahead: no D3D12 device";
			} else {
				// Half the threads: each of these compiles can take gigabytes in the driver.
				const std::size_t threads = std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2u, 1u, 16u);
				const auto built = PSOManager::GetInstance().BuildRecordedComputePipelines(kMinimumBytecode, threads, kBudget);
				line = std::format("GPU pipelines built ahead: {} created, {} refused by the device, {} recorded without current bytecode, "
					"{} left after {} s; {:.1f} s on {} threads", built.created, built.failed, built.notStored, built.left, kBudget.count(),
					std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), threads);
			}
		} catch (const std::exception& error) {
			line = std::format("GPU pipelines not built ahead: {}", error.what());
		}
		if (ownDevice) {
			PSOManager::GetInstance().Cleanup();
			devices.Cleanup();
		}
	}
	spdlog::info("{}", line);
	return line;
}

br::assets::LoweredMaterialDescriptions br::assets::LowerGltfFileMaterials(const std::string& filePath)
{
	LoweredMaterialDescriptions result;
	const std::string file = std::filesystem::path(filePath).filename().string();
	for (const MaterialGraphSource& source : GlTFLoader::MaterialGraphSourcesOfFile(filePath)) {
		++result.descriptions;
		br::materials::MaterialDescriptionGraph converted = br::materials::BuildMaterialGraphSourceGraph(source);
		if (!converted.Covered()) {
			++result.gaps;
			continue;
		}
		MaterialProgramContent content;
		content.name = file + "#" + source.gltf.name;
		content.graph = std::make_shared<const org::materials::graph::MaterialGraph>(std::move(converted.graph));
		result.content.push_back(std::move(content));
	}
	return result;
}

br::assets::LoweredMaterialDescriptions br::assets::LowerMaterialDescriptions(
	std::span<const std::shared_ptr<const MaterialDescription>> descriptions)
{
	LoweredMaterialDescriptions result;
	// Each description once (content shares descriptions widely), and with a normal texture also its twins in both decodes.
	std::vector<std::shared_ptr<const MaterialDescription>> tried;
	{
		std::unordered_set<const MaterialDescription*> seen;
		const std::array<std::vector<uint32_t>, 2> decodes{ std::vector<uint32_t>{ 0u, 1u, 4u }, std::vector<uint32_t>{ 0u, 1u, 2u } };
		for (const auto& description : descriptions) {
			if (!description || !seen.insert(description.get()).second) continue;
			tried.push_back(description);
			const auto& normal = description->normal;
			const bool hasNormal = normal.texture != nullptr || !normal.sourcePath.empty();
			if (!hasNormal) continue;
			for (const auto& channels : decodes) {
				if (normal.channels.size() >= 3u && std::equal(channels.begin(), channels.end(), normal.channels.begin())) continue;
				auto twin = std::make_shared<MaterialDescription>(*description);
				twin->normal.channels = channels;
				tried.push_back(std::move(twin));
			}
		}
	}
	result.descriptions = tried.size();
	std::vector<std::optional<MaterialProgramContent>> lowered(tried.size());
	std::atomic<std::size_t> gaps{ 0 };
	TaskSchedulerManager::GetInstance().ParallelFor("br::assets::LowerMaterialDescriptions", tried.size(), [&](std::size_t index) {
		br::materials::MaterialDescriptionGraph converted = br::materials::BuildMaterialDescriptionGraph(*tried[index]);
		if (!converted.Covered()) {
			gaps.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		MaterialProgramContent content;
		content.name = tried[index]->name;
		content.hostDebug = converted.terrain;
		content.graph = std::make_shared<const org::materials::graph::MaterialGraph>(std::move(converted.graph));
		lowered[index] = std::move(content);
	});
	for (auto& content : lowered) {
		if (content) result.content.push_back(std::move(*content));
	}
	result.gaps = gaps.load();
	return result;
}

br::assets::LoweredMaterialDescriptions br::assets::LowerMaterialGraphSources(
	std::span<const std::shared_ptr<const MaterialGraphSource>> sources)
{
	LoweredMaterialDescriptions result;
	std::vector<std::shared_ptr<const MaterialGraphSource>> tried;
	{
		std::unordered_set<const MaterialGraphSource*> seen;
		for (const auto& source : sources) {
			if (!source || !seen.insert(source.get()).second) continue;
			tried.push_back(source);
			if (source->kind != MaterialGraphSourceKind::Skyrim || !source->skyrim.surface.normal.texture.Present()) continue;
			// Both decodes (the block's form of 0,1,4 and 0,1,2: reconstructZ with channels 0,1,2), the stated one once.
			for (const bool reconstructZ : { true, false }) {
				const org::materials::graph::library::NormalSlot& normal = source->skyrim.surface.normal;
				const bool stated = normal.texture.channels[0] == 0u && normal.texture.channels[1] == 1u && normal.texture.channels[2] == 2u &&
					normal.reconstructZ == reconstructZ;
				if (stated) continue;
				auto twin = std::make_shared<MaterialGraphSource>(*source);
				twin->skyrim.surface.normal.reconstructZ = reconstructZ;
				for (uint8_t i = 0; i < 3u; ++i) twin->skyrim.surface.normal.texture.channels[i] = i;
				tried.push_back(std::move(twin));
			}
		}
	}
	result.descriptions = tried.size();
	std::vector<std::optional<MaterialProgramContent>> lowered(tried.size());
	std::atomic<std::size_t> gaps{ 0 };
	TaskSchedulerManager::GetInstance().ParallelFor("br::assets::LowerMaterialGraphSources", tried.size(), [&](std::size_t index) {
		br::materials::MaterialDescriptionGraph converted = br::materials::BuildMaterialGraphSourceGraph(*tried[index]);
		if (!converted.Covered() || !converted.error.empty()) {
			gaps.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		const MaterialGraphSource& source = *tried[index];
		MaterialProgramContent content;
		content.name = source.kind == MaterialGraphSourceKind::Skyrim ? source.skyrim.name
			: source.kind == MaterialGraphSourceKind::Gltf ? source.gltf.name
			: source.row ? source.row->name : source.documentMaterial;
		content.graph = std::make_shared<const org::materials::graph::MaterialGraph>(std::move(converted.graph));
		lowered[index] = std::move(content);
	});
	for (auto& content : lowered) {
		if (content) result.content.push_back(std::move(*content));
	}
	result.gaps = gaps.load();
	return result;
}

br::assets::LoweredMaterialDescriptions br::assets::LowerMaterials(std::span<const std::shared_ptr<Material>> materials)
{
	std::vector<std::shared_ptr<const MaterialGraphSource>> sources;
	std::vector<std::shared_ptr<const MaterialDescription>> descriptions;
	for (const auto& material : materials) {
		if (!material) continue;
		if (auto source = material->GetGraphSource()) sources.push_back(std::move(source));
		else if (auto description = material->GetProgramSource()) descriptions.push_back(std::move(description));
	}
	LoweredMaterialDescriptions result = LowerMaterialGraphSources(sources);
	LoweredMaterialDescriptions described = LowerMaterialDescriptions(descriptions);
	std::ranges::move(described.content, std::back_inserter(result.content));
	result.descriptions += described.descriptions;
	result.gaps += described.gaps;
	return result;
}

std::string br::assets::MaterialProgramArchiveProblem()
{
	const auto& store = br::render::BrMaterialProgramSources();
	const ::org::materials::ProgramSetRead read = store.ReadArchive();
	if (read.archive) return {};
	return "the material program archive " + org::PathText(store.ArchiveFile()) + (read.rejected.empty() ? " is missing" : " is not readable: " + read.rejected);
}

namespace {

// The compile options content and the archive's entries name (MaterialProgramContent::options); nullopt for another name.
std::optional<org::materials::graph::CompileOptions> ProgramOptionsNamed(const std::string& name)
{
	if (name == "content") return br::render::ContentProgramOptions();
	if (name == br::render::kContentMaximalOptionsName) return br::render::ContentMaximalProgramOptions();
	if (name == "plain") return br::render::MaterialProgramPlainOptions();
	return std::nullopt;
}

} // namespace

br::assets::ContentProgramIdentity br::assets::IdentifyContentProgram(const MaterialProgramContent& content)
{
	ContentProgramIdentity identity;
	if (!content.graph) return identity;
	const org::materials::graph::CompileResult compiled = org::materials::graph::CompileMaterial(*content.graph, *br::render::ContentProgramProviders(),
		ProgramOptionsNamed(content.options).value_or(br::render::ContentProgramOptions()));
	if (!compiled.Ok() || org::materials::graph::HasErrors(compiled.diagnostics) || !compiled.program || !compiled.program->fitted) {
		identity.error = compiled.program && !compiled.program->fitted ? std::string("the program does not fit")
																		: org::materials::graph::FormatDiagnostics(compiled.diagnostics);
		return identity;
	}
	identity.program = compiled.program->hash.value;
	identity.coverageClass = org::materials::graph::CoverageClassName(compiled.program->coverage.cls);
	if (compiled.program->family.valid) {
		identity.familyMaximal = compiled.program->family.maximal.value;
		identity.familyFunction = compiled.program->family.function;
	}
	return identity;
}

namespace {

// The material program preprocess: BasicRenderer's side of the materials module's warm program cache
// (ORGMaterials/ProgramWarmCache.h), which decides what to compile, keeps the program-set archive and prunes the program files.
// Here are the variants a launch compiles programs in (kProgramVariants) and the compile function (CompileWarmPrograms): the
// variants' pipelines (PlanProgramWork, CompileProgramVariants), the ray tracing work over them (PlanRayTracing,
// CompileRecordedRayPasses, CompilePathTraceHits) and the recorded passes that name them (RecompileRecordedPasses).

using ProviderRegistries = std::vector<std::shared_ptr<const org::materials::graph::ProviderRegistry>>;

// A variant of a program: what compiles it, and with which bits.
struct ProgramVariant {
	enum class Kind {
		Evaluation, // the program bin's pipeline (RequestBrMaterialEvaluationProgram): `bits` on its bin key
		Forward,    // a blended program's forward AVBOIT and deep visibility bucket (stages 6, 6c, 14b); bits: skinned geometry
		Coverage,   // a programmable coverage's bucket (OP6.3b); bits: skinned geometry
		PathTrace,  // the path tracer's closest hit (stage 9)
	};
	uint32_t needs; // the programs that need it (::org::materials::ProgramVariantBits)
	const char* name;
	Kind kind;
	uint64_t bits;
};

// The variants a launch compiles programs in. The preprocess sees no meshes, so it compiles the voxel variant of every two-sided
// program (CLod forks voxels for double-sided parts; the runtime makes it at bind for a row with voxel geometry, stage 5b) and
// both geometry keys of every forward and coverage bucket. The debug variants are the host's debug views and the terrain RVT
// telemetry (owner decision 2026-12-14: no first-use compile for the telemetry switch), on both geometries.
constexpr auto kProgramVariants = [] {
	using namespace ::org::materials;
	using namespace br::render;
	using Kind = ProgramVariant::Kind;
	constexpr uint32_t reyesDebug = kProgramVariantReyes | kProgramVariantDebug;
	return std::to_array<ProgramVariant>({
		{ 0u, "", Kind::Evaluation, 0u },
		{ kProgramVariantReyes, "Reyes", Kind::Evaluation, kMaterialProgramReyesPatchGeometry },
		{ kProgramVariantDebug, "debug views", Kind::Evaluation, kMaterialProgramHostDebugViews },
		{ kProgramVariantDebug, "RVT telemetry", Kind::Evaluation, kMaterialProgramHostRvtTelemetry },
		{ kProgramVariantDebug, "debug views, RVT telemetry", Kind::Evaluation, kMaterialProgramHostDebugViews | kMaterialProgramHostRvtTelemetry },
		{ reyesDebug, "Reyes, debug views", Kind::Evaluation, kMaterialProgramReyesPatchGeometry | kMaterialProgramHostDebugViews },
		{ reyesDebug, "Reyes, RVT telemetry", Kind::Evaluation, kMaterialProgramReyesPatchGeometry | kMaterialProgramHostRvtTelemetry },
		{ reyesDebug, "Reyes, debug views, RVT telemetry", Kind::Evaluation,
			kMaterialProgramReyesPatchGeometry | kMaterialProgramHostDebugViews | kMaterialProgramHostRvtTelemetry },
		{ kProgramVariantVoxel, "voxel", Kind::Evaluation, kMaterialProgramVoxelGeometry },
		{ kProgramVariantRayHit, "ray hit", Kind::Evaluation, kMaterialProgramRayHitGeometry },
		{ kProgramVariantForward, "forward", Kind::Forward, 0u },
		{ kProgramVariantForward, "forward, skinned", Kind::Forward, 1u },
		{ kProgramVariantCoverageBuckets, "coverage", Kind::Coverage, 0u },
		{ kProgramVariantCoverageBuckets, "coverage, skinned", Kind::Coverage, 1u },
		{ kProgramVariantPathTrace, "path trace", Kind::PathTrace, 0u },
	});
}();

// The plan's requests as pipelines (PlanProgramWork).
struct ProgramWork {
	// Each evaluation variant's program bin key (the program's precompile key with the variant's bits) and name.
	std::vector<std::pair<br::render::MaterialBinKey, std::string>> evaluation;
	std::vector<uint64_t> evaluationBytes; // each evaluation variant's program text size, for the compile order (CT2)
	std::vector<std::pair<uint32_t, std::string>> forwardFlags;  // blended programs' forward bucket flags, and names
	std::vector<std::pair<uint32_t, std::string>> coverageFlags; // programmable coverage's bucket flags, and names
	// The path tracer's closest hits, one per program.
	struct PathTraceHit {
		std::vector<org::modules::PipelineShaderDefine> defines; // the program's bin defines
		bool proxy = false;
		bool transmits = false;             // whether its surface transmits (D136)
		std::vector<std::string> resources; // the resource sets it reads (OP9.7)
		uint64_t bytes = 0;                 // its program text size (compile order, CT2)
	};
	std::vector<PathTraceHit> pathTrace;
};

ProgramWork PlanProgramWork(const ::org::materials::WarmCachePlan& plan, br::assets::ContentMaterialPrograms& result)
{
	using namespace br::render;
	ProgramWork out;
	// Each program's bin defines and, on first use, the precompile key or slot of this process's own that stands for them: the
	// variants' defines are then the runtime's (BrMaterialEvaluationProgramDefines, OP5c.4). A proxy's key's defines end with
	// MATERIALS_PROGRAM_PROXY, as the table registers the proxy (BrMaterialPrograms.cpp).
	struct Registered {
		std::vector<org::modules::PipelineShaderDefine> defines;
		std::optional<MaterialBinKey> key;
		std::optional<uint32_t> forwardSlot, coverageSlot;
	};
	std::vector<Registered> registered(plan.programs.size());
	for (const auto& request : plan.requests) {
		const ::org::materials::WarmCacheProgram& program = plan.programs[request.program];
		const ProgramVariant& variant = kProgramVariants[request.variant];
		Registered& own = registered[request.program];
		if (own.defines.empty()) own.defines = ContentProgramBinDefines(program.source);
		std::string name = program.source.fileName;
		if (program.proxy || variant.name[0] != '\0')
			name += std::format(" ({}{}{})", program.proxy ? "proxy" : "", program.proxy && variant.name[0] != '\0' ? ", " : "", variant.name);
		switch (variant.kind) {
		case ProgramVariant::Kind::Evaluation:
			if (!own.key) own.key = RegisterBrMaterialProgramPrecompileKey(own.defines, program.proxy);
			out.evaluation.emplace_back(*own.key | variant.bits, std::move(name));
			out.evaluationBytes.push_back(program.source.source.size());
			if (variant.bits == kMaterialProgramRayHitGeometry) ++result.rayHitVariants;
			else if (program.proxy) ++result.proxyVariants;
			else if ((variant.needs & ::org::materials::kProgramVariantDebug) != 0u) ++result.debugVariants;
			else if (variant.bits == kMaterialProgramReyesPatchGeometry) ++result.reyesVariants;
			else if (variant.bits == kMaterialProgramVoxelGeometry) ++result.voxelVariants;
			break;
		case ProgramVariant::Kind::Forward:
			if (!own.forwardSlot) own.forwardSlot = RegisterBrMaterialForwardPrecompileSlot(own.defines);
			out.forwardFlags.emplace_back(BrMaterialProgramForwardFlags(program.program->twoSided, variant.bits != 0u, *own.forwardSlot), std::move(name));
			break;
		case ProgramVariant::Kind::Coverage:
			if (!own.coverageSlot) own.coverageSlot = RegisterBrMaterialCoveragePrecompileSlot(own.defines, *program.program);
			out.coverageFlags.emplace_back(BrMaterialProgramCoverageFlags(program.program->twoSided, variant.bits != 0u, *own.coverageSlot), std::move(name));
			break;
		case ProgramVariant::Kind::PathTrace:
			// The proxy runs in every scene, transmitting or not, and reads no provider's resources.
			out.pathTrace.push_back({ own.defines, program.proxy, program.proxy || program.source.transmits,
				program.proxy ? std::vector<std::string>{} : program.source.resources, program.source.source.size() });
			break;
		}
	}
	return out;
}

// Runs the work longest first (CT2): `lanes` loop bodies each take the next item in cost order until none is left, so the long
// compiles start at once and the loop ends on short ones instead of waiting on a long one a lane drew last (the same lanes as
// the path tracer's closest hits, D138). tbb's parallel_for alone splits the index range, so its thieves start the far end first.
struct OrderedCompile {
	std::string kind; // what the times are reported by (CompileCostReport)
	uint64_t cost = 0;
	std::function<void()> run;
};
void RunLongestFirst(std::string_view name, std::vector<OrderedCompile>& work)
{
	std::ranges::stable_sort(work, [](const OrderedCompile& a, const OrderedCompile& b) { return a.cost > b.cost; });
	br::CompileCostReport report;
	std::atomic<std::size_t> next{ 0 };
	const std::size_t lanes = (std::min)(work.size(), std::size_t{ 4 } * (std::max)(1u, std::thread::hardware_concurrency()));
	TaskSchedulerManager::GetInstance().ParallelFor(name, lanes, [&](std::size_t) {
		for (std::size_t item = next.fetch_add(1, std::memory_order_relaxed); item < work.size(); item = next.fetch_add(1, std::memory_order_relaxed))
			report.Time(work[item].kind, work[item].cost, work[item].run);
	});
	report.Log(name);
}

// The evaluation variants, the compose stages, and blended and programmable coverage programs' raster pipelines: one loop, longest
// first (CT2; three loops before, each waiting for its slowest compile).
void CompileProgramVariants(ProgramWork& written, br::assets::ContentMaterialPrograms& result)
{
	using namespace br::render;
	// Once, before any description is made (CLod's raster descriptions read its host services).
	if (!written.evaluation.empty() || !written.forwardFlags.empty() || !written.coverageFlags.empty())
		br::assets::InitializeShaderArtifactCompiler();
	std::mutex mutex;
	std::vector<OrderedCompile> work;
	// An evaluation variant's estimated cost: its program's text, more for the geometry and debug variants that compile more of
	// the host around it (Reyes patch fetch, the debug views and RVT telemetry, voxel fetch).
	uint64_t evaluationBytes = 0;
	std::vector<std::vector<org::modules::PipelineShaderDefine>> defines;
	for (std::size_t index = 0; index < written.evaluation.size(); ++index) {
		const MaterialBinKey key = written.evaluation[index].first;
		defines.push_back(BrMaterialEvaluationProgramDefines(key));
		const uint64_t bytes = written.evaluationBytes[index];
		evaluationBytes += bytes;
		uint64_t cost = bytes * 4u;
		std::string kind = "evaluation";
		if ((key & kMaterialProgramReyesPatchGeometry) != 0u) cost *= 2u, kind += " reyes";
		if ((key & kMaterialProgramHostDebugViews) != 0u) cost = cost * 3u / 2u, kind += " debug";
		if ((key & kMaterialProgramHostRvtTelemetry) != 0u) cost = cost * 9u / 8u, kind += " rvt";
		if ((key & kMaterialProgramVoxelGeometry) != 0u) cost = cost * 5u / 4u, kind += " voxel";
		work.push_back({ std::move(kind), cost, [&, index] {
			const auto& name = written.evaluation[index].second;
			const auto desc = ::org::materials::evaluation::ProgramPipelineDesc(written.evaluation[index].first, defines[index]);
			ShaderInfoBundle info;
			info.computeShader = ToShaderInfo(desc.shader);
			const auto start = std::chrono::steady_clock::now();
			try {
				PrecompileDescription(desc, info);
			} catch (const std::exception& error) {
				spdlog::error("Content material programs: {} did not compile: {}", name, error.what());
				std::scoped_lock lock(mutex);
				result.derivedFailures.push_back(name);
				return;
			}
			// The slowest program's resolve, a compile on a store miss (Materials_Cutover.md stage 4f, P2).
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			std::scoped_lock lock(mutex);
			if (ms > result.slowestMs) {
				result.slowestMs = ms;
				result.slowest = name;
			}
		} });
	}
	// The raster pipelines' costs relative to the evaluation's: a forward pipeline shades with a program's kernel (about one
	// evaluation variant), a coverage bucket's pipeline evaluates only its coverage slice.
	const uint64_t averageEvaluation = written.evaluation.empty() ? 1u : (std::max)(uint64_t{ 1 }, evaluationBytes * 4u / written.evaluation.size());

	// The compose stages' pipelines (OP7.6), which no program changes, over the registered overlay sources (the terrain's,
	// registered here as a runtime registers it; BrMaterialComposeFieldDefines). A scene's first opted-in object builds nothing.
	std::vector<org::modules::ComputePipelineDesc> overlayDescs;
	if (!defines.empty()) {
		RegisterBrTerrainOverlaySource();
		overlayDescs = ::org::materials::evaluation::ComposePipelineDescs(BrMaterialComposeFieldDefines(), {});
	}
	for (std::size_t index = 0; index < overlayDescs.size(); ++index) {
		work.push_back({ "compose", averageEvaluation, [&, index] {
			const auto& desc = overlayDescs[index];
			ShaderInfoBundle info;
			info.computeShader = ToShaderInfo(desc.shader);
			try {
				PrecompileDescription(desc, info);
			} catch (const std::exception& error) {
				spdlog::error("Content material programs: {} did not compile: {}", desc.name, error.what());
				std::scoped_lock lock(mutex);
				result.derivedFailures.push_back(desc.name);
			}
		} });
	}

	// Blended programs' forward AVBOIT and deep visibility pipelines (stages 6, 14b): occupancy, capture, and shading for each
	// switchable host flag set
	// (the same list as the switchable variants above), as the program table requests them for the bucket (stage 6b: all at
	// the first commit).
	const auto& forwardFlags = written.forwardFlags;
	std::vector<std::pair<uint32_t, std::pair<org::clod::CLodRasterOutputKind, uint32_t>>> forwardWork;
	std::atomic<std::size_t> forwardFailed{ 0 };
	if (!forwardFlags.empty()) {
		std::vector<std::pair<org::clod::CLodRasterOutputKind, uint32_t>> kinds{ { org::clod::CLodRasterOutputKind::AVBOITOccupancy, 0u },
			{ org::clod::CLodRasterOutputKind::AVBOIT, 0u } };
		for (const uint32_t flags : BrSwitchableHostPipelineFlagSets()) {
			kinds.emplace_back(org::clod::CLodRasterOutputKind::AVBOITShading, flags);
			// Deep visibility's capture shades with the same kernel (stage 14b, DeepVisibilityOutput.hlsl).
			kinds.emplace_back(org::clod::CLodRasterOutputKind::DeepVisibility, flags);
		}
		for (const auto& [rasterFlags, name] : forwardFlags) {
			for (const auto& kind : kinds) forwardWork.emplace_back(rasterFlags, kind);
		}
	}
	for (std::size_t index = 0; index < forwardWork.size(); ++index) {
		work.push_back({ "forward pipeline", averageEvaluation, [&, index] {
			const auto& [rasterFlags, kind] = forwardWork[index];
			const auto desc = org::clod::CLodHardwareRasterPipelineDesc(kind.first, rasterFlags, false, false, kind.second);
			ShaderInfoBundle info;
			if (desc.mesh) info.meshShader = ToShaderInfo(*desc.mesh);
			if (desc.pixel) info.pixelShader = ToShaderInfo(*desc.pixel);
			try {
				PrecompileDescription(desc, info);
			} catch (const std::exception& error) {
				forwardFailed.fetch_add(1, std::memory_order_relaxed);
				spdlog::error("Content material programs: a forward AVBOIT pipeline did not compile: {}", error.what());
				std::scoped_lock lock(mutex);
				result.derivedFailures.push_back(std::format("forward pipeline (raster flags {:#x}, kind {}, host flags {:#x})", rasterFlags,
					static_cast<int>(kind.first), kind.second));
			}
		} });
	}

	// Programmable coverage's buckets (OP6.3b): every raster's pipeline, as the program table requests them at the first commit.
	// Program raster keys (OP6.5): a row whose program's alpha test or two-sidedness gives other raster flags than its
	// material's draws in that key's bucket with every raster's pipeline (BrMaterialProgramTable::CommitKeyBuckets). The
	// preprocess does not see which rows differ, so it compiles every key, both geometry keys, as a coverage bucket's.
	auto& coverageFlags = written.coverageFlags;
	std::size_t keyFlagSets = 0;
	if (!written.pathTrace.empty()) { // any program
		std::vector<uint32_t> keys;
		for (const bool alphaTest : { false, true }) {
			for (const bool twoSided : { false, true }) keys.push_back(BrMaterialProgramKeyFlags(alphaTest, twoSided));
		}
		std::ranges::sort(keys);
		keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
		for (const uint32_t key : keys) {
			for (const uint32_t skinned : { 0u, static_cast<uint32_t>(MaterialRasterFlagsSkinned) }) {
				coverageFlags.emplace_back(key | skinned, "program raster key");
				++keyFlagSets;
			}
		}
	}
	std::atomic<std::size_t> coverageFailed{ 0 };
	constexpr std::size_t kPerBucket = 5u;
	for (std::size_t index = 0; index < coverageFlags.size() * kPerBucket; ++index) {
		work.push_back({ "coverage pipeline", (std::max)(uint64_t{ 1 }, averageEvaluation / 4u), [&, index] {
			const uint32_t rasterFlags = coverageFlags[index / kPerBucket].first;
			const std::size_t kind = index % kPerBucket;
			ShaderInfoBundle info;
			try {
				if (kind < 3u) {
					const auto desc = kind == 2u ? org::clod::CLodHardwareRasterPipelineDesc(org::clod::CLodRasterOutputKind::VirtualShadow, rasterFlags, false)
						: org::clod::CLodHardwareRasterPipelineDesc(org::clod::CLodRasterOutputKind::VisibilityBuffer, rasterFlags, false, kind == 1u);
					if (desc.mesh) info.meshShader = ToShaderInfo(*desc.mesh);
					if (desc.pixel) info.pixelShader = ToShaderInfo(*desc.pixel);
					PrecompileDescription(desc, info);
				} else {
					const auto desc = org::clod::CLodSoftwareRasterPipelineDesc(rasterFlags,
						kind == 4u ? org::clod::CLodRasterOutputKind::VirtualShadow : org::clod::CLodRasterOutputKind::VisibilityBuffer);
					info.computeShader = ToShaderInfo(desc.shader);
					PrecompileDescription(desc, info);
				}
			} catch (const std::exception& error) {
				coverageFailed.fetch_add(1, std::memory_order_relaxed);
				spdlog::error("Content material programs: a coverage bucket pipeline did not compile: {}", error.what());
				std::scoped_lock lock(mutex);
				result.derivedFailures.push_back(std::format("coverage pipeline (raster flags {:#x}, kind {})", rasterFlags, kind));
			}
		} });
	}

	RunLongestFirst("br::assets::PreprocessMaterialPrograms::Shaders", work);
	if (!forwardFlags.empty()) {
		result.forwardPrograms = forwardFlags.size() / 2u;
		result.forwardPipelines = forwardWork.size() - forwardFailed.load();
	}
	if (!coverageFlags.empty()) {
		result.coveragePrograms = (coverageFlags.size() - keyFlagSets) / 2u;
		result.coveragePipelines = coverageFlags.size() * kPerBucket - coverageFailed.load();
	}
}

// The ray tracing work over the programs, planned before any compile (PlanRayTracing: the ray hit defines and the path tracer's
// unions), then compiled in two parts that run beside the evaluation variants (CompileWarmPrograms): the recorded ray passes and the terrain RVT's land-form bake
// (CompileRecordedRayPasses), and the path tracer's closest hits (CompilePathTraceHits), the longest compiles of a preprocess.
struct RayTracingPlan {
	std::array<std::vector<std::pair<std::wstring, std::wstring>>, 2> rayLeadings; // per BR_RAY_TRANSLUCENT_ROWS (D173)
	std::vector<br::render::PathTraceProgramUnion> pathTraceUnions;
};

RayTracingPlan PlanRayTracing(const ProviderRegistries& registries, const ProgramWork& programs, const ::org::materials::ProgramDispatch* coverageDispatch,
	br::assets::ContentMaterialPrograms& result)
{
	RayTracingPlan plan;
	// The coverage dispatch over the programmable coverage cases (OP6.3c), the set a runtime starts with: every recorded pipeline that traces CLod's BVH (CLodRtHitShader) compiled again with its defines ahead of its own, as the runtime
	// declares them (CLodRtHitDefines). No case: no dispatch, and those pipelines stay as recorded. The path tracer's library takes
	// the same defines first (below; PathTracePass.h MakePathTraceState).
	// D173: the ray hit defines end with BR_RAY_TRANSLUCENT_ROWS (BrMaterialRayHitDefines), whether any row is ray translucent, which
	// a launch's scene decides and changes at runtime: every recorded ray pass is compiled for both values, with or without a dispatch.
	if (coverageDispatch) {
		result.coverageCases = coverageDispatch->cases.size();
		result.coverageDispatch = coverageDispatch->includePath;
	}
	auto& rayLeadings = plan.rayLeadings;
	for (std::size_t translucent = 0; translucent < rayLeadings.size(); ++translucent) {
		for (auto& define : br::render::BrMaterialRayHitDefines(coverageDispatch, translucent != 0u))
			rayLeadings[translucent].emplace_back(std::move(define.name), std::move(define.value));
	}

	// The provider resource sets the programs read (OP8.2, BrProviderResources.h), which the archive holds as the set a runtime
	// starts with, so a warm launch declares them from its first graph and holds no program. The path tracer's library names their
	// resources (its slot file), after the coverage dispatch's defines, as the runtime compiles it (MakePathTraceState).
	// A launch seeds the sets its registered providers name (BrMaterialProgramSources' resource filter, OP9.7), so a launch with
	// fewer provider libraries declares fewer: the closest hits are compiled for each registry's sets (one library each).
	std::vector<std::vector<std::pair<std::wstring, std::wstring>>> pathTraceLeadings;
	std::vector<std::vector<std::string>> pathTraceUnions; // each library's sets: a program's hit only where its sets all are
	{
		// The registries are the base and the base with opt-in provider libraries, each a superset of a smaller one (the demo's:
		// with the splats, with the splats and the example providers). A library's sets are those its registry names beyond the
		// smaller ones; a launch registers any of the libraries, so its sets are the base's with any subset of theirs. The sets are
		// every registered interface the registry names, read by a written program or not, as a launch's library names them
		// (BrProviderResourceSlotSets): a program bound later changes no closest hit's slot list.
		std::vector<std::vector<std::string>> named;
		for (const auto& registry : registries) named.push_back(br::render::BrProviderResourceSlotSets(*registry));
		std::ranges::sort(named, [](const auto& a, const auto& b) { return a.size() < b.size(); });
		std::vector<std::string> baseSets = named.empty() ? std::vector<std::string>{} : named.front();
		std::vector<std::vector<std::string>> libraries;
		std::vector<std::string> seen = baseSets;
		for (std::size_t i = 1; i < named.size(); ++i) {
			std::vector<std::string> own;
			for (const std::string& set : named[i]) {
				if (std::ranges::find(seen, set) == seen.end()) own.push_back(set);
			}
			if (own.empty()) continue;
			seen.insert(seen.end(), own.begin(), own.end());
			libraries.push_back(std::move(own));
		}
		std::vector<std::vector<std::string>> unions;
		const std::size_t combinations = libraries.size() < 8u ? (std::size_t{ 1 } << libraries.size()) : 1u;
		for (std::size_t mask = 0; mask < combinations; ++mask) {
			std::vector<std::string> names = baseSets;
			for (std::size_t l = 0; l < libraries.size(); ++l) {
				if (mask & (std::size_t{ 1 } << l)) names.insert(names.end(), libraries[l].begin(), libraries[l].end());
			}
			std::ranges::sort(names);
			if (std::ranges::find(unions, names) == unions.end()) unions.push_back(std::move(names));
		}
		// Each union once per ray hit variant (D173) and per scene transmission (PATH_TRACE_SCENE_TRANSMITS, D136): the closest hits
		// key on the main library's slot list, not its defines.
		for (const auto& rayLeading : rayLeadings) {
			for (const auto& names : unions) {
				for (const wchar_t* transmits : { L"0", L"1" }) {
					pathTraceUnions.push_back(names);
					auto& pathTraceLeading = pathTraceLeadings.emplace_back(rayLeading);
					for (auto& define : br::render::BrProviderResourceSlotDefines(names)) pathTraceLeading.emplace_back(std::move(define.name), std::move(define.value));
					pathTraceLeading.emplace_back(br::render::kPathTraceSceneTransmitsDefine, transmits);
				}
			}
		}
	}

	// Each program's and the proxy's path tracer closest hit (stage 9: compiled at runtime when the program appears,
	// PathTracePrograms.h), against the path tracer's default library and against its library for each polynomial lens, which
	// a setting turns on at runtime (stage 10), each with the coverage dispatch's defines first (OP6.3c2). Every union's
	// closest hits compile in one parallel loop (D138): one loop per union waited on each union's slowest closest hit.
	for (std::size_t u = 0; u < pathTraceLeadings.size(); ++u) {
		br::render::PathTraceProgramUnion programUnion;
		for (const ProgramWork::PathTraceHit& hit : programs.pathTrace) {
			const bool covered = std::ranges::all_of(hit.resources, [&](const std::string& set) {
				return std::ranges::find(pathTraceUnions[u], set) != pathTraceUnions[u].end(); });
			if (!covered) continue;
			programUnion.binDefines.push_back(hit.defines);
			programUnion.proxy.push_back(hit.proxy);
			programUnion.transmits.push_back(hit.transmits);
			programUnion.cost.push_back(hit.bytes);
		}
		if (programUnion.binDefines.empty()) continue;
		programUnion.leading = pathTraceLeadings[u];
		plan.pathTraceUnions.push_back(std::move(programUnion));
	}
	return plan;
}

// Pipelines a launch may ask for whether or not a recorded run did, compiled from the descriptions their passes declare.
template<class Desc>
void PrecompileDescribedPipelines(const std::vector<Desc>& pipelines, br::assets::ContentMaterialPrograms& result)
{
	std::vector<uint8_t> compiled(pipelines.size(), 0);
	TaskSchedulerManager::GetInstance().ParallelFor("br::assets::PreprocessMaterialPrograms::Described", pipelines.size(),
		[&](std::size_t index) { compiled[index] = TryPrecompileComputePipeline(pipelines[index]) ? 1 : 0; });
	for (std::size_t index = 0; index < pipelines.size(); ++index) {
		if (compiled[index]) result.describedPipelines += 1;
		else result.derivedFailures.push_back("pipeline " + pipelines[index].name);
	}
}

// The recorded pipelines that trace CLod's BVH, compiled again with each ray hit variant's defines first (PlanRayTracing), and
// the terrain RVT's land-form bake.
void CompileRecordedRayPasses(const RayTracingPlan& plan, br::assets::ContentMaterialPrograms& result)
{
	for (const auto& rayLeading : plan.rayLeadings) {
		result.coverageRayBundles += PSOManager::GetInstance().PrecompileRecordedShaderBundlesWithLeadingDefines(rayLeading,
			[](const ShaderInfo& compute) { return br::render::CLodRtHitShader(compute.filename, compute.target); });
	}
	// The ray traced subsurface pass runs only with content that has the extension, so the recorded runs may never have had it: from
	// its descriptions, with the same defines.
	std::vector<br::ComputePipelineDesc> subsurface{ br::render::RayTracedSubsurfaceResolvePipeline() };
	for (const auto& rayLeading : plan.rayLeadings) {
		std::vector<br::PipelineShaderDefine> defines;
		for (const auto& [name, value] : rayLeading) defines.push_back({ name, value });
		subsurface.push_back(br::render::RayTracedSubsurfaceTracePipeline(defines, false));
		subsurface.push_back(br::render::RayTracedSubsurfaceTracePipeline(std::move(defines), true));
	}
	PrecompileDescribedPipelines(subsurface, result);

	// The terrain RVT's host bake under the land form: every recorded page generation pipeline (the custom form's, which
	// a run with the RVT records) compiled again with the bake's defines after its own, as Terrain.cpp's DeclareBake appends
	// them, so a land-form launch finds it whichever form the recorded runs used.
	if (const auto bake = br::render::BrTerrainLandRvtBake()) {
		std::vector<std::pair<std::wstring, std::wstring>> trailing = { { L"TERRAIN_RVT_HOST_BAKE", L"1" } };
		for (const auto& define : bake->defines) trailing.emplace_back(define.name, define.value);
		result.terrainBakeBundles = PSOManager::GetInstance().PrecompileRecordedShaderBundlesWithTrailingDefines(trailing,
			[](const ShaderInfo& compute) {
				return compute.entryPoint == L"TerrainRvtGeneratePagesCS" && compute.filename.ends_with(L"TerrainRvt.hlsl");
			}, &result.terrainBakeBundlesRecorded);
	} else {
		result.derivedFailures.push_back("terrain RVT bake (land form): its program did not compile");
	}
}

// The path tracer's closest hits (PlanRayTracing's unions), longest first (PrecompilePathTraceProgramLibraries).
void CompilePathTraceHits(const RayTracingPlan& plan, br::assets::ContentMaterialPrograms& result)
{
	if (plan.pathTraceUnions.empty()) return;
	auto pathTrace = br::render::PrecompilePathTraceProgramLibraries(plan.pathTraceUnions, br::lens::LensManager::PolynomialShaderDefineSets());
	result.pathTraceHits += pathTrace.compiled;
	for (auto& failure : pathTrace.failed) result.derivedFailures.push_back("path tracer closest hit " + std::move(failure));
}

// Recorded passes that name the programs: displacing passes with the displacement dispatch, and passes that include a program file
// another generator named.
void RecompileRecordedPasses(const ::org::materials::WarmCachePlan& plan, br::assets::ContentMaterialPrograms& result)
{
	// The displacement dispatch over the displacing programs (stage 4c2), the set a runtime starts with: every recorded displacing
	// pass (a bundle with MATERIALS_DISPLACEMENT_DISPATCH) compiled again with it.
	if (plan.displacement) {
		result.displacementCases = plan.displacement->cases.size();
		result.displacementDispatch = plan.displacement->includePath;
		result.displacingBundles = PSOManager::GetInstance().PrecompileRecordedShaderBundlesWithDefine(
			br::render::kMaterialDisplacementDispatchDefine, plan.displacement->defineValue);
	}
	// CLod's displacing passes themselves, from their descriptions: they run only with displacing content, so the recorded runs may
	// never have had one. Without a displacing program a launch declares them with no variant.
	org::clod::CLodDisplacementVariant displacement;
	if (plan.displacement) displacement.defines.push_back({ br::render::kMaterialDisplacementDispatchDefine, plan.displacement->defineValue });
	const std::vector<org::modules::ComputePipelineDesc> displacing{
		org::clod::CLodWithDisplacementVariant(org::clod::CLodReyesPatchRasterPipelineDesc(), displacement),
		org::clod::CLodWithDisplacementVariant(org::clod::CLodReyesPatchVirtualShadowRasterPipelineDesc(), displacement) };
	PrecompileDescribedPipelines(displacing, result);

	// Lines the replay skipped, of programs it could not know: this run's content gives them (their files are written by now).
	result.skippedBundles = PSOManager::GetInstance().CompileSkippedRecordedShaderBundles();

	// Known programs whose file was another generator's: a recorded pipeline that includes the old file (a contributor's
	// pass names its program's file and namespace; no program bin of the preprocess's covers it) compiled again with the new one,
	// so the runtime that registers the program again finds its pipelines compiled.
	std::map<std::pair<std::wstring, std::wstring>, std::wstring> renames;
	for (const auto& rename : plan.renames) {
		const auto before = ::org::materials::evaluation::ProgramBinDefines(rename.oldInclude, rename.oldNamespace);
		const auto after = ::org::materials::evaluation::ProgramBinDefines(rename.newInclude, rename.newNamespace);
		for (std::size_t i = 0; i < before.size() && i < after.size(); ++i) {
			if (before[i].name != L"MATERIAL_PROGRAM_FILE" && before[i].name != L"MATERIAL_PROGRAM") continue;
			renames[{ before[i].name, before[i].value }] = after[i].value;
		}
	}
	result.renamedPrograms = plan.renames.size();
	if (!renames.empty()) result.renamedBundles = PSOManager::GetInstance().PrecompileRecordedShaderBundlesRenamingDefines(renames);
}

// The warm cache's compile function. The compiles run in two lanes that share the workers (CT2): the path tracer's closest hits,
// the longest compiles, start at once beside the evaluation variants and the raster pipelines (then the recorded ray passes),
// instead of after them; each lane orders its own work longest first.
void CompileWarmPrograms(const ::org::materials::WarmCachePlan& plan, const ProviderRegistries& registries, br::assets::ContentMaterialPrograms& result)
{
	ProgramWork work = PlanProgramWork(plan, result);
	const RayTracingPlan rayTracing = PlanRayTracing(registries, work, plan.coverage.get(), result);
	br::assets::InitializeShaderArtifactCompiler();
	br::assets::ContentMaterialPrograms pathTrace; // the closest hits' lane's counts and failures, merged below
	TaskSchedulerManager::GetInstance().RunTaskGroup("br::assets::PreprocessMaterialPrograms::Compile", [&](const auto& spawn) {
		spawn([&] { CompilePathTraceHits(rayTracing, pathTrace); });
		spawn([&] {
			CompileProgramVariants(work, result);
			CompileRecordedRayPasses(rayTracing, result);
		});
	});
	result.pathTraceHits += pathTrace.pathTraceHits;
	for (auto& failure : pathTrace.derivedFailures) result.derivedFailures.push_back(std::move(failure));
	RecompileRecordedPasses(plan, result);
}

} // namespace

br::assets::ContentMaterialPrograms br::assets::PreprocessMaterialPrograms(const MaterialProgramPreprocess& request)
{
	ContentMaterialPrograms result;
	result.content = request.content.size();

	::org::materials::WarmCacheRequest cache;
	cache.completeContent = request.completeContent;
	cache.knownUsage = request.knownUsage;
	for (const MaterialProgramContent& content : request.content) cache.content.push_back({ content.name, content.graph, content.options, content.hostDebug });
	// The terrain program in both its forms (OP7.2; OP9.4: custom node and land, BR_TERRAIN_FORM), which every terrain row binds
	// whatever its description (its terrain set and sample flags are instance values).
	for (const auto form : { br::materials::TerrainMaterialForm::CustomNode, br::materials::TerrainMaterialForm::Land }) {
		try {
			cache.content.push_back({ form == br::materials::TerrainMaterialForm::Land ? "terrain (land)" : "terrain (custom node)",
				std::make_shared<const org::materials::graph::MaterialGraph>(br::materials::BuildTerrainMaterialGraph({}, form)), "content", true });
		} catch (const std::exception&) {
			result.failed += 1; // BrTerrain.cpp logged the document's diagnostics
		}
	}

	::org::materials::WarmCacheHost host;
	for (const ProgramVariant& variant : kProgramVariants) host.variants.push_back({ variant.needs, variant.name });
	host.options = ProgramOptionsNamed;
	// The providers, the modules' provider libraries among them (OP8.2: registered before anything compiles), as snapshots.
	host.registries = request.providers;
	if (host.registries.empty()) host.registries.push_back(br::render::ContentProgramProviders());
	// Every material renders through the proxy until its own program is live, on every geometry (stage 5c).
	if (const auto* proxy = br::render::BrMaterialProxyProgram()) host.proxy = &proxy->source;
	host.compile = [&](const ::org::materials::WarmCachePlan& plan) { CompileWarmPrograms(plan, host.registries, result); };
	host.parallelFor = [](std::size_t count, const std::function<void(std::size_t)>& body) {
		TaskSchedulerManager::GetInstance().ParallelFor("br::assets::PreprocessMaterialPrograms::Programs", count, body);
	};
	// The compile manifest's lines that name the files about to go.
	host.pruning = [](const std::vector<std::string>& includePaths) { PSOManager::GetInstance().PruneRetiredRecordedShaderBundles(includePaths); };
	host.log = br::render::BrMaterialModuleLog;

	const ::org::materials::WarmCacheResult cached = ::org::materials::UpdateWarmCache(br::render::BrMaterialProgramSources(), host, cache);
	result.archived = cached.archived;
	result.usage = cached.usage;
	result.usageUnreadable = cached.usageUnreadable;
	result.knownCompiled = cached.knownCompiled;
	result.notReproduced = cached.notReproduced;
	result.dropped = cached.dropped;
	result.archiveRejected = cached.archiveRejected;
	result.generation = cached.generation;
	result.archiveWritten = cached.archiveWritten;
	result.failed += cached.failed;
	result.programs = cached.programs;
	result.unwritten = cached.unwritten;
	result.prunedFiles = cached.pruned.files;
	for (const std::string& failure : cached.failures) {
		spdlog::error("Content material programs: not written: {}", failure);
		result.derivedFailures.push_back(failure);
	}
	return result;
}

std::string br::assets::ContentMaterialPrograms::Describe() const
{
	return std::format("{} descriptions tried, {} programs compiled ({} Reyes variants, {} voxel variants, {} proxy variants, {} ray hit variants, {} debug view variants); {} not "
		"covered (gaps), {} did not compile, {} not written; slowest program {:.0f} ms ({}); displacement dispatch {} over {} programs, {} "
		"displacing pass bundles compiled with it; {} blended programs, {} forward AVBOIT pipelines; {} programmable coverage programs, {} "
		"coverage bucket pipelines; coverage dispatch {} over {} programs, {} ray tracing pipeline bundles compiled with it; {} path tracer "
		"closest hits; {} derived "
		"shaders did not compile; program-set archive{} generation {}: {} content graphs, {} archived programs, {} usage files ({} unreadable), "
		"{} known programs compiled again, {} not reproduced, {} dropped unseen{}",
		descriptions, programs, reyesVariants, voxelVariants, proxyVariants, rayHitVariants, debugVariants, gaps, failed, unwritten, slowestMs, slowest.empty() ? "none" : slowest,
		displacementDispatch.empty() ? "none" : displacementDispatch, displacementCases, displacingBundles, forwardPrograms, forwardPipelines, coveragePrograms, coveragePipelines,
		coverageDispatch.empty() ? "none" : coverageDispatch, coverageCases, coverageRayBundles, pathTraceHits,
		derivedFailures.size(), archiveWritten ? "" : " (not written)", generation, content, archived, usage, usageUnreadable, knownCompiled,
		notReproduced, dropped, archiveRejected.empty() ? std::string() : "; the previous archive was another build's: " + archiveRejected) +
		std::format("; {} known programs renamed, {} recorded bundles compiled with their new files", renamedPrograms, renamedBundles) +
		std::format("; {} recorded bundles the replay had skipped", skippedBundles) +
		std::format("; {} pipelines compiled from their descriptions", describedPipelines) +
		std::format("; terrain RVT land bake: {} bundles compiled ({} as recorded)", terrainBakeBundles, terrainBakeBundlesRecorded) +
		std::format("; {} generated files nothing names deleted", prunedFiles);
}

std::string br::assets::RecordedShaderArtifacts::Describe() const
{
	return std::format("{} resolved; {} generated program sources restored from the archive; {} not compiled because their program "
		"source is not archived (recorded by an older build); {} dropped because they no longer compile; {} skipped because no launch is "
		"known to ask for their programs; {} switchable variants "
		"(deferred shading, CLod deep visibility resolve, terrain material evaluation), {} did not compile",
		resolved, restoredProgramSources, sourceNotArchived, failed, skippedPrograms, switchableVariants, switchableFailed);
}

std::shared_ptr<const org::materials::graph::ProviderRegistry> br::assets::ContentProgramProviderSnapshot()
{
	return br::render::ContentProgramProviders();
}

std::string br::assets::FinishShaderArtifactBatch(std::string_view batch)
{
	return br::shaderstore::FinishBatch(batch);
}

br::assets::ProtectedShaderArtifactsReport br::assets::BeginProtectedShaderArtifacts(std::string_view run)
{
	auto report = br::shaderstore::BeginProtectedSet(run);
	return { report.ok, std::move(report.line) };
}

br::assets::ProtectedShaderArtifactsReport br::assets::CommitProtectedShaderArtifacts(std::string_view run, ProtectedShaderArtifacts mode)
{
	auto report = br::shaderstore::CommitProtectedSet(run, mode == ProtectedShaderArtifacts::Add
		? org::services::ShaderStoreProtect::Add : org::services::ShaderStoreProtect::Replace);
	return { report.ok, std::move(report.line) };
}
