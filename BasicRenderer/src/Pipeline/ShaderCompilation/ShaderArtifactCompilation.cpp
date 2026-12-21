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
#include <tuple>
#include <unordered_set>

#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Assets/MaterialDescription.h>
#include <Materials/ProgramSetArchive.h>
#include <SlabCore/MaterialGraphSerial.h>
#include <SlabCore/MaterialHlsl.h>
#include <SlabCore/MaterialProviders.h>
#include <SlabCore/SlabTables.h>

#include "Assets/Import/GlTF/GlTFLoader.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include <BasicRenderer/Pipeline/RasterBucketFlags.h>
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Pipeline/ShaderVariantRequestService.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodRasterPipelines.h"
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

} // namespace

void br::assets::RegisterHeadlessStaticImportSettings()
{
	auto& settings = SettingsManager::GetInstance();
	const auto clipmapCount = static_cast<std::uint8_t>(VsmDefaultClipmapCount);
	settings.registerSetting<std::uint8_t>("numDirectionalLightCascades", clipmapCount);
	settings.registerSetting<std::vector<float>>(
		"directionalLightCascadeSplits",
		std::vector<float>(clipmapCount, 1.0f));
	settings.registerSetting<float>("directionalShadowSceneExtent", 0.0f);
	settings.registerSetting<CLodSoftwareRasterMode>(
		CLodSoftwareRasterModeSettingName, CLodSoftwareRasterMode::Compute);
	settings.registerSetting<CLodVSMRasterMode>(
		CLodVSMRasterModeSettingName, CLodVSMRasterMode::Standard);
	settings.registerSetting<CLodTransparencyMode>(
		CLodTransparencyModeSettingName, CLodTransparencyMode::Disabled);
	settings.registerSetting<bool>(CLodDisableReyesRasterizationSettingName, false);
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
		const auto desc = ::materials::evaluation::ProgramPipelineDesc(key, br::render::BrMaterialEvaluationProgramDefines(key));
		ShaderInfoBundle info;
		info.computeShader = ToShaderInfo(desc.shader);
		PrecompileDescription(desc, info);
		return;
	}
	// CLod's variants, from the descriptions its passes request (AVBOIT shading for host flags 0).
	ShaderInfoBundle info;
	if (normalized.kind == ShaderVariantKind::ClusterLODSoftwareRaster) {
		const auto desc = clod::CLodSoftwareRasterPipelineDesc(normalized.materialRasterFlags, normalized.rasterOutputKind);
		info.computeShader = ToShaderInfo(desc.shader);
		PrecompileDescription(desc, info);
		return;
	}
	const auto outputKind = ShaderVariantRasterOutputKind(normalized.kind);
	if (!outputKind) return;
	const auto desc = clod::CLodHardwareRasterPipelineDesc(*outputKind, normalized.materialRasterFlags, normalized.wireframe,
		normalized.singleView);
	if (desc.mesh) info.meshShader = ToShaderInfo(*desc.mesh);
	if (desc.pixel) info.pixelShader = ToShaderInfo(*desc.pixel);
	PrecompileDescription(desc, info);
}

void br::assets::PrecompileShaderBundleArtifact(const ShaderInfoBundle& shaderInfoBundle)
{
	PSOManager::GetInstance().PrecompileShaderBundleArtifact(shaderInfoBundle);
}

br::assets::RecordedShaderArtifacts br::assets::PrecompileRecordedShaderArtifacts()
{
	RecordedShaderArtifacts result;
	// Program bundles name generated files that the runtime which recorded them wrote under its own folder; the archive beside
	// the manifest brings them here first (BrMaterialPrograms.h).
	result.restoredProgramSources = br::render::RestoreArchivedMaterialProgramSources();
	const auto replay = PSOManager::GetInstance().PrecompileRecordedShaderBundles();
	result.resolved = replay.resolved;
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
			for (uint32_t variant = 0; variant < 8u; ++variant) { // PSOManager::DeferredPipelineDesc's variants
				const auto desc = pso.DeferredPipelineDesc(flags, mode, variant);
				Switchable entry{ desc.shader.path, desc.shader.entry, desc.shader.target, {} };
				for (const auto& define : desc.defines) entry.defines.emplace_back(define.name, define.value);
				list.push_back(std::move(entry));
			}
		}
	}
	for (const UINT flags : flagSets) {
		const auto desc = clod::CLodDeepVisibilityResolvePipelineDesc(flags);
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
		content.graph = std::make_shared<const slab::mg::MaterialGraph>(std::move(converted.graph));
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
		content.graph = std::make_shared<const slab::mg::MaterialGraph>(std::move(converted.graph));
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
				const slab::mg::library::NormalSlot& normal = source->skyrim.surface.normal;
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
		content.graph = std::make_shared<const slab::mg::MaterialGraph>(std::move(converted.graph));
		lowered[index] = std::move(content);
	});
	for (auto& content : lowered) {
		if (content) result.content.push_back(std::move(*content));
	}
	result.gaps = gaps.load();
	return result;
}

std::string br::assets::MaterialProgramArchiveProblem()
{
	const auto& store = br::render::BrMaterialProgramSources();
	const ::materials::ProgramSetRead read = store.ReadArchive();
	if (read.archive) return {};
	return "the material program archive " + store.ArchiveFile().string() + (read.rejected.empty() ? " is missing" : " is not readable: " + read.rejected);
}

br::assets::ContentProgramIdentity br::assets::IdentifyContentProgram(const MaterialProgramContent& content)
{
	ContentProgramIdentity identity;
	if (!content.graph) return identity;
	std::optional<slab::mg::CompileOptions> plain;
	if (content.options == "plain") {
		plain.emplace();
		plain->tables = &slab::BakedSlabTables();
	} else if (content.options == br::render::kContentMaximalOptionsName) {
		plain = br::render::ContentMaximalProgramOptions();
	} else if (content.options != "content") {
		return identity;
	}
	const slab::mg::CompileResult compiled = slab::mg::CompileMaterial(*content.graph, *br::render::ContentProgramProviders(),
		plain ? *plain : br::render::ContentProgramOptions());
	if (!compiled.Ok() || slab::mg::HasErrors(compiled.diagnostics) || !compiled.program || !compiled.program->fitted) {
		identity.error = compiled.program && !compiled.program->fitted ? std::string("the program does not fit")
																		: slab::mg::FormatDiagnostics(compiled.diagnostics);
		return identity;
	}
	identity.program = compiled.program->hash.value;
	identity.coverageClass = slab::mg::CoverageClassName(compiled.program->coverage.cls);
	if (compiled.program->family.valid) {
		identity.familyMaximal = compiled.program->family.maximal.value;
		identity.familyFunction = compiled.program->family.function;
	}
	return identity;
}

namespace {

// PreprocessMaterialPrograms' steps, in order: identify the programs (IdentifyPrograms), write their sources and list their variants
// (WritePrograms), compile the variants (CompileProgramVariants), the ray tracing work over them (CompileRayTracing), the recorded
// passes that name them (RecompileRecordedPasses), and the program-set archive (WriteProgramArchive).

// The most known programs not reproduced that the preprocess lists by name (the rest are counted).
constexpr std::size_t kListedFailures = 16u;

using ProviderRegistries = std::vector<std::shared_ptr<const slab::mg::ProviderRegistry>>;

// What to compile (OP9.7): the content given, the terrain program in both its forms (OP7.2; OP9.4: custom node and land,
// BR_TERRAIN_FORM), which every terrain row binds whatever its description (its terrain set and sample flags are instance
// values), and known usage: the archive's programs and the runtimes' usage files, each with the identity it must reproduce.
struct PreprocessItem {
	std::string name;
	std::shared_ptr<const slab::mg::MaterialGraph> graph;
	std::string options;
	bool hostDebug = false;
	uint64_t identity = 0;   // known: the identity to reproduce (0: content)
	std::string source;      // known: the archived graph's bytes
	::materials::ProgramSetEntry link; // known: the program's link (bound and unbound), which picks its registry
	bool seen = true;        // content and usage: seen this generation (an archived entry's last sighting is in `link`)
};

// The programs the items give, by hash (IdentifyPrograms).
struct IdentifiedPrograms {
	std::vector<PreprocessItem> items;
	// One generated file per program.
	std::map<uint64_t, slab::mg::GeneratedProgram> programs;
	std::unordered_set<uint64_t> twoSided; // programs with two-sided coverage, by hash (their voxel variant, below)
	std::unordered_set<uint64_t> blended;  // blended programs, by hash (their forward AVBOIT pipelines, below)
	// Programmable coverage's programs, by hash (their coverage buckets' pipelines, below; OP6.3b).
	std::map<uint64_t, std::shared_ptr<const slab::mg::Program>> coverage;
	// Programs with the host's evaluation debug dimensions (MaterialProgramBinding::hostEvaluationDebug: the terrain program, and
	// a program whose reads note their defaults, GeneratedProgram::notesDefaults, as BrMaterialPrograms.cpp EnsureProgram has it).
	std::unordered_set<uint64_t> hostDebug;
	// The archive's entries, by program: the source that made it and when it was last seen (OP9.7).
	std::map<uint64_t, ::materials::ProgramSetEntry> entries;
	uint32_t generation = 0;
};

// The written programs and the variants to compile for them (WritePrograms).
struct WrittenPrograms {
	// Each evaluation variant's program bin key (the program's precompile key with the variant's bits) and name.
	std::vector<std::pair<br::render::MaterialBinKey, std::string>> evaluation;
	std::vector<uint64_t> evaluationBytes; // each evaluation variant's program text size, for the compile order (CT2)
	std::vector<slab::mg::GeneratedProgram> written;
	std::vector<slab::mg::GeneratedProgram> coverageCases; // programmable coverage's cases (OP6.3c)
	std::vector<std::pair<uint32_t, std::string>> forwardFlags; // blended programs' forward bucket flags (stages 6, 6c), and names
	std::vector<std::pair<uint32_t, std::string>> coverageFlags; // programmable coverage's bucket flags (OP6.3b), and names
	std::vector<std::vector<org::modules::PipelineShaderDefine>> pathTraceDefines; // each program's bin defines (stage 9), and
	std::vector<bool> pathTraceProxy;                                              // whether it is the proxy
	std::vector<bool> pathTraceTransmits;                                          // whether its surface transmits (D136)
	std::vector<std::vector<std::string>> pathTraceResources;                      // the resource sets it reads (OP9.7)
	std::vector<uint64_t> pathTraceBytes;                                          // its program text size (compile order, CT2)
};

IdentifiedPrograms IdentifyPrograms(const br::assets::MaterialProgramPreprocess& request, const ProviderRegistries& registries,
	br::assets::ContentMaterialPrograms& result)
{
	IdentifiedPrograms out;
	auto& store = br::render::BrMaterialProgramSources();
	const auto optionsFor = [](const std::string& name) -> std::optional<slab::mg::CompileOptions> {
		if (name == "content") return br::render::ContentProgramOptions();
		if (name == br::render::kContentMaximalOptionsName) return br::render::ContentMaximalProgramOptions();
		if (name == "plain") {
			slab::mg::CompileOptions plain;
			plain.tables = &slab::BakedSlabTables();
			return plain;
		}
		return std::nullopt;
	};

	std::vector<PreprocessItem>& items = out.items;
	for (const br::assets::MaterialProgramContent& content : request.content) {
		if (content.graph) items.push_back({ content.name, content.graph, content.options, content.hostDebug, 0u, {}, {}, true });
	}
	for (const auto form : { br::materials::TerrainMaterialForm::CustomNode, br::materials::TerrainMaterialForm::Land }) {
		try {
			items.push_back({ form == br::materials::TerrainMaterialForm::Land ? "terrain (land)" : "terrain (custom node)",
				std::make_shared<const slab::mg::MaterialGraph>(br::materials::BuildTerrainMaterialGraph({}, form)), "content", true, 0u, {}, {}, true });
		} catch (const std::exception&) {
			result.failed += 1; // BrTerrain.cpp logged the document's diagnostics
		}
	}
	uint32_t previousGeneration = 0;
	if (request.knownUsage) {
		const ::materials::ProgramSetRead archived = store.ReadArchive();
		if (archived.archive) {
			result.archiveRejected = archived.rejected;
			previousGeneration = archived.archive->generation;
			for (const ::materials::ProgramSetEntry& entry : archived.archive->programs) {
				++result.archived;
				items.push_back({ entry.name, nullptr, entry.options, entry.hostDebug, entry.identity, entry.source, entry, false });
			}
		} else if (!archived.rejected.empty()) {
			result.archiveRejected = archived.rejected; // another format: its programs are lost, the runtimes' usage brings them back
		}
		for (::materials::ProgramSetEntry& entry : store.TakeUsage(&result.usageUnreadable)) {
			++result.usage;
			std::string source = std::move(entry.source);
			items.push_back({ entry.name, nullptr, entry.options, entry.hostDebug, entry.identity, std::move(source), std::move(entry), true });
		}
	}
	// A generation is a preprocess of the whole content. One without it (shaders only, a partial selection) says nothing about which
	// programs the content still gives, so it ages none.
	const uint32_t generation = request.completeContent ? previousGeneration + 1u : (std::max)(previousGeneration, 1u);
	const uint32_t today = ::materials::ProgramSetToday();
	result.generation = generation;
	out.generation = generation;

	// Convert (known items) and compile in parallel; keep one generated file per program.
	std::mutex mutex;
	auto& programs = out.programs;
	auto& twoSided = out.twoSided;
	auto& blended = out.blended;
	auto& coverage = out.coverage;
	auto& hostDebug = out.hostDebug;
	auto& entries = out.entries;
	std::unordered_set<uint64_t> usedByRuntime; // the programs of the usage files taken
	// The items giving each program (indices into `items`): its entry's name, options and source graph are the smallest item's,
	// by name, then options, then the graph's bytes, so the archive does not depend on which compile finished first.
	std::map<uint64_t, std::vector<std::size_t>> givers;
	std::atomic<std::size_t> failed{ 0 }, knownCompiled{ 0 }, notReproduced{ 0 }, dropped{ 0 };
	std::vector<std::string> notReproducedNames;
	TaskSchedulerManager::GetInstance().ParallelFor("br::assets::PreprocessMaterialPrograms::Compile", items.size(), [&](std::size_t index) {
		const PreprocessItem& item = items[index];
		const bool known = item.identity != 0u;
		// An archived entry the content stopped giving, or that no runtime has used for long enough (ProgramSetArchive.h).
		if (known && !item.seen && ::materials::ProgramSetEntryExpired(item.link, generation, today)) {
			dropped.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		std::shared_ptr<const slab::mg::MaterialGraph> graph = item.graph;
		if (!graph) {
			std::string error;
			auto read = slab::mg::DeserializeMaterialGraph(item.source, error);
			if (!read) {
				notReproduced.fetch_add(1, std::memory_order_relaxed);
				std::scoped_lock lock(mutex);
				notReproducedNames.push_back(std::format("{} ({})", item.name, error));
				return;
			}
			graph = std::make_shared<const slab::mg::MaterialGraph>(std::move(*read));
		}
		const auto options = optionsFor(item.options);
		if (!options) {
			notReproduced.fetch_add(1, std::memory_order_relaxed);
			std::scoped_lock lock(mutex);
			notReproducedNames.push_back(std::format("{} (options '{}')", item.name, item.options));
			return;
		}
		// Content against the first registry; a known program against the registry that binds exactly its link (the providers it
		// bound at their versions, none of the names it left unbound), else the first.
		std::shared_ptr<const slab::mg::ProviderRegistry> providers = registries.front();
		if (known) {
			for (const auto& registry : registries) {
				if (::materials::ProgramSetLinkMatches(item.link, *registry)) {
					providers = registry;
					break;
				}
			}
		}
		slab::mg::CompileResult compiled = slab::mg::CompileMaterial(*graph, *providers, *options);
		if (!compiled.Ok() || slab::mg::HasErrors(compiled.diagnostics) || !compiled.program || !compiled.program->fitted) {
			failed.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		const uint64_t hash = compiled.program->hash.value;
		if (known) {
			if (hash != item.identity) {
				// The graph no longer gives the program the runtime made (another library or compiler, or a registry this process does
				// not have): its new program is compiled anyway, and the runtime's own bind makes the rest.
				notReproduced.fetch_add(1, std::memory_order_relaxed);
				std::scoped_lock lock(mutex);
				notReproducedNames.push_back(std::format("{} ({:016x} now {:016x})", item.name, item.identity, hash));
			} else {
				knownCompiled.fetch_add(1, std::memory_order_relaxed);
			}
		}
		{
			std::scoped_lock lock(mutex);
			::materials::ProgramSetEntry& entry = entries[hash];
			entry.identity = hash;
			givers[hash].push_back(index);
			entry.hostDebug = entry.hostDebug || item.hostDebug;
			entry.lastSeen = (std::max)(entry.lastSeen, item.seen ? generation : item.link.lastSeen);
			entry.lastSeenDay = (std::max)(entry.lastSeenDay, item.seen || item.link.lastSeenDay == 0u ? today : item.link.lastSeenDay);
			entry.lastContent = (std::max)(entry.lastContent, known ? item.link.lastContent : generation);
			if (known && item.seen) usedByRuntime.insert(hash);
			if (item.hostDebug) hostDebug.insert(hash);
			if (programs.contains(hash)) return;
		}
		auto source = slab::mg::GenerateProgramHlsl(*compiled.program, *providers, store.Hlsl());
		if (!source.ok) {
			failed.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		std::scoped_lock lock(mutex);
		if (programs.contains(hash)) return;
		if (source.notesDefaults) hostDebug.insert(hash);
		if (compiled.program->twoSided) twoSided.insert(hash);
		if (compiled.program->alphaMode == slab::mg::AlphaMode::Blend) blended.insert(hash);
		if (br::render::BrMaterialProgramHasCoverageBuckets(*compiled.program, 0u)) coverage.emplace(hash, compiled.program);
		::materials::SetProgramSetLink(entries[hash], *compiled.program);
		entries[hash].fileName = source.fileName;
		entries[hash].ns = source.ns;
		programs.emplace(hash, std::move(source));
	});
	// A program the content stopped giving but runtimes still register is theirs from now on. The first generation without it does not
	// decide: its usage files can be launches of the content before the change.
	if (request.completeContent) {
		for (const uint64_t hash : usedByRuntime) {
			::materials::ProgramSetEntry& entry = entries[hash];
			if (entry.lastContent != 0u && entry.lastContent + 2u <= generation) entry.lastContent = 0u;
		}
	}
	// Each entry's source: the smallest giver's. Graphs are serialized only to break a tie on name and options.
	for (auto& [hash, indices] : givers) {
		::materials::ProgramSetEntry& entry = entries[hash];
		const auto sourceOf = [&](std::size_t i) { return items[i].graph ? slab::mg::SerializeMaterialGraph(*items[i].graph) : items[i].source; };
		const auto byName = [&](std::size_t a, std::size_t b) {
			return std::tie(items[a].name, items[a].options) < std::tie(items[b].name, items[b].options);
		};
		std::size_t best = *std::min_element(indices.begin(), indices.end(), byName);
		std::string source = sourceOf(best);
		for (const std::size_t i : indices) {
			if (i == best || byName(best, i)) continue;
			std::string other = sourceOf(i);
			if (other < source) {
				best = i;
				source = std::move(other);
			}
		}
		entry.name = items[best].name;
		entry.options = items[best].options;
		entry.source = std::move(source);
	}
	result.failed += failed.load();
	result.knownCompiled = knownCompiled.load();
	result.notReproduced = notReproduced.load();
	result.dropped = dropped.load();
	std::sort(notReproducedNames.begin(), notReproducedNames.end());
	for (std::size_t i = 0; i < notReproducedNames.size() && i < kListedFailures; ++i)
		spdlog::warn("Material programs (preprocess): known program not reproduced: {}", notReproducedNames[i]);
	return out;
}

WrittenPrograms WritePrograms(const IdentifiedPrograms& identified, br::assets::ContentMaterialPrograms& result)
{
	using namespace br::render;
	WrittenPrograms out;
	// Each program's evaluation variants, as the program bin's pipeline compiles them (RequestBrMaterialEvaluationProgram): the
	// bin keys a runtime dispatches, whose defines BrMaterialEvaluationProgramDefines gives (OP5c.4), under a precompile key of this
	// process's own (RegisterBrMaterialProgramPrecompileKey).
	uint64_t bytes = 0; // the current program's text, each variant's estimated compile cost
	const auto addEvaluation = [&](MaterialBinKey variant, std::string name) {
		out.evaluation.emplace_back(variant, std::move(name));
		out.evaluationBytes.push_back(bytes);
	};
	for (const auto& [hash, source] : identified.programs) {
		bytes = source.source.size();
		std::string error;
		auto programDefines = WriteContentProgramSource(source, error);
		if (programDefines.empty()) {
			++result.unwritten;
			spdlog::warn("Content material programs: {} not compiled: {}", source.fileName, error);
			continue;
		}
		const MaterialBinKey key = RegisterBrMaterialProgramPrecompileKey(programDefines, false);
		const bool displaces = ::materials::DisplacementCase(source) != 0u;
		// A displacing program's Reyes fetch variant (stage 4c2: made at bind, BrMaterialPrograms.h; the terrain program's too: it
		// displaces through its slice, OP7.3).
		if (displaces) {
			addEvaluation(key | kMaterialProgramReyesPatchGeometry, source.fileName + " (Reyes)");
			++result.reyesVariants;
		}
		// The terrain program's debug views (MaterialBinKeys.h kMaterialProgramHostDebugViews), on both its geometries, as the terrain
		// evaluation's warm list had them; a program noting its defaults the same (on the Reyes geometry only when it displaces).
		// The RVT telemetry variants too (kMaterialProgramHostRvtTelemetry, with and without the debug views; owner decision
		// 2026-12-14: no first-use compile for the telemetry switch).
		if (identified.hostDebug.contains(hash)) {
			for (const bool reyesPatch : { false, true }) {
				if (reyesPatch && !displaces) continue;
				for (const uint32_t dims : { 1u, 2u, 3u }) {
					MaterialBinKey variant = key;
					if (reyesPatch) variant |= kMaterialProgramReyesPatchGeometry;
					if ((dims & 1u) != 0u) variant |= kMaterialProgramHostDebugViews;
					if ((dims & 2u) != 0u) variant |= kMaterialProgramHostRvtTelemetry;
					addEvaluation(variant, source.fileName + (reyesPatch ? " (Reyes" : " (") + (reyesPatch ? ", " : "") +
						(dims == 1u ? "debug views)" : dims == 2u ? "RVT telemetry)" : "debug views, RVT telemetry)"));
					++result.debugVariants;
				}
			}
		}
		// A two-sided program's voxel fetch variant (stage 5b): the runtime makes it at bind when a material row bound to the
		// program has voxel geometry, and CLod forks voxels for double-sided parts. The preprocess does not see meshes, so it
		// compiles the variant for every two-sided program.
		if (identified.twoSided.contains(hash)) {
			addEvaluation(key | kMaterialProgramVoxelGeometry, source.fileName + " (voxel)");
			++result.voxelVariants;
		}
		// Its ray hit variant (stage 7: made with the program, BrMaterialPrograms.h), what reflection hits evaluate through.
		addEvaluation(key | kMaterialProgramRayHitGeometry, source.fileName + " (ray hit)");
		++result.rayHitVariants;
		// A blended program's forward buckets (stages 6 and 6c: made at bind, BrMaterialPrograms.h), without displacement, as the
		// table makes them. The preprocess does not see meshes, so it compiles the skinned geometry key for every blended program.
		if (identified.blended.contains(hash) && !displaces) {
			const uint32_t slot = RegisterBrMaterialForwardPrecompileSlot(programDefines);
			for (const bool skinned : { false, true })
				out.forwardFlags.emplace_back(BrMaterialProgramForwardFlags(identified.twoSided.contains(hash), skinned, slot), source.fileName);
		}
		// A programmable coverage's buckets (OP6.3b: made at bind, BrMaterialPrograms.h), without displacement, as the table makes
		// them, both geometry keys.
		const auto coverage = identified.coverage.find(hash);
		if (coverage != identified.coverage.end() && !displaces) {
			const uint32_t slot = RegisterBrMaterialCoveragePrecompileSlot(programDefines, *coverage->second);
			for (const bool skinned : { false, true })
				out.coverageFlags.emplace_back(BrMaterialProgramCoverageFlags(identified.twoSided.contains(hash), skinned, slot), source.fileName);
		}
		// A coverage case (OP6.3c): its coverage in the ray tracing pipelines' dispatch (CompileRayTracing).
		if (coverage != identified.coverage.end() && ::materials::CoverageCase(*coverage->second, source) != 0u)
			out.coverageCases.push_back(source);
		out.pathTraceDefines.push_back(programDefines);
		out.pathTraceProxy.push_back(false);
		out.pathTraceTransmits.push_back(source.transmits);
		out.pathTraceResources.push_back(source.resources);
		out.pathTraceBytes.push_back(source.source.size());
		addEvaluation(key, source.fileName);
		out.written.push_back(source);
	}
	// The proxy program (stage 5c): every material renders through it until its own program is live, on every geometry. Its key's
	// defines end with MATERIALS_PROGRAM_PROXY, as the table registers the proxy (BrMaterialPrograms.cpp).
	if (const auto* proxy = BrMaterialProxyProgram()) {
		std::string error;
		auto programDefines = WriteContentProgramSource(proxy->source, error);
		if (programDefines.empty()) {
			spdlog::warn("Content material programs: the proxy program not written: {}", error);
		} else {
			out.pathTraceDefines.push_back(programDefines);
			out.pathTraceProxy.push_back(true);
			out.pathTraceTransmits.push_back(true);
			out.pathTraceResources.emplace_back();
			out.pathTraceBytes.push_back(proxy->source.source.size());
			bytes = proxy->source.source.size();
			const MaterialBinKey key = RegisterBrMaterialProgramPrecompileKey(std::move(programDefines), true);
			for (const MaterialBinKey variant : { MaterialBinKey{ 0u }, kMaterialProgramReyesPatchGeometry, kMaterialProgramVoxelGeometry,
					kMaterialProgramRayHitGeometry }) {
				addEvaluation(key | variant, proxy->source.fileName + " (proxy)");
				++(variant == kMaterialProgramRayHitGeometry ? result.rayHitVariants : result.proxyVariants);
			}
		}
	}
	result.programs = out.evaluation.size() - result.reyesVariants - result.voxelVariants - result.proxyVariants - result.rayHitVariants -
		result.debugVariants;
	return out;
}

// Runs the work longest first (CT2): `lanes` loop bodies each take the next item in cost order until none is left, so the long
// compiles start at once and the loop ends on short ones instead of waiting on a long one a lane drew last (the same lanes as
// the path tracer's closest hits, D138). tbb's parallel_for alone splits the index range, so its thieves start the far end first.
struct OrderedCompile {
	uint64_t cost = 0;
	std::function<void()> run;
};
void RunLongestFirst(std::string_view name, std::vector<OrderedCompile>& work)
{
	std::ranges::stable_sort(work, [](const OrderedCompile& a, const OrderedCompile& b) { return a.cost > b.cost; });
	std::atomic<std::size_t> next{ 0 };
	const std::size_t lanes = (std::min)(work.size(), std::size_t{ 4 } * (std::max)(1u, std::thread::hardware_concurrency()));
	TaskSchedulerManager::GetInstance().ParallelFor(name, lanes, [&](std::size_t) {
		for (std::size_t item = next.fetch_add(1, std::memory_order_relaxed); item < work.size(); item = next.fetch_add(1, std::memory_order_relaxed))
			work[item].run();
	});
}

// The evaluation variants, the compose stages, and blended and programmable coverage programs' raster pipelines: one loop, longest
// first (CT2; three loops before, each waiting for its slowest compile).
void CompileProgramVariants(WrittenPrograms& written, br::assets::ContentMaterialPrograms& result)
{
	using namespace br::render;
	// Once, before any description is made (CLod's raster descriptions read its host services).
	if (!written.evaluation.empty() || !written.forwardFlags.empty() || !written.coverageFlags.empty() || !written.written.empty())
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
		const uint64_t bytes = index < written.evaluationBytes.size() ? written.evaluationBytes[index] : 1u;
		evaluationBytes += bytes;
		uint64_t cost = bytes * 4u;
		if ((key & kMaterialProgramReyesPatchGeometry) != 0u) cost *= 2u;
		if ((key & kMaterialProgramHostDebugViews) != 0u) cost = cost * 3u / 2u;
		if ((key & kMaterialProgramHostRvtTelemetry) != 0u) cost = cost * 9u / 8u;
		if ((key & kMaterialProgramVoxelGeometry) != 0u) cost = cost * 5u / 4u;
		work.push_back({ cost, [&, index] {
			const auto& name = written.evaluation[index].second;
			const auto desc = ::materials::evaluation::ProgramPipelineDesc(written.evaluation[index].first, defines[index]);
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
		overlayDescs = ::materials::evaluation::ComposePipelineDescs(BrMaterialComposeFieldDefines(), {});
	}
	for (std::size_t index = 0; index < overlayDescs.size(); ++index) {
		work.push_back({ averageEvaluation, [&, index] {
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
	std::vector<std::pair<uint32_t, std::pair<CLodRasterOutputKind, uint32_t>>> forwardWork;
	std::atomic<std::size_t> forwardFailed{ 0 };
	if (!forwardFlags.empty()) {
		std::vector<std::pair<CLodRasterOutputKind, uint32_t>> kinds{ { CLodRasterOutputKind::AVBOITOccupancy, 0u },
			{ CLodRasterOutputKind::AVBOIT, 0u } };
		for (const uint32_t flags : BrSwitchableHostPipelineFlagSets()) {
			kinds.emplace_back(CLodRasterOutputKind::AVBOITShading, flags);
			// Deep visibility's capture shades with the same kernel (stage 14b, DeepVisibilityOutput.hlsl).
			kinds.emplace_back(CLodRasterOutputKind::DeepVisibility, flags);
		}
		for (const auto& [rasterFlags, name] : forwardFlags) {
			for (const auto& kind : kinds) forwardWork.emplace_back(rasterFlags, kind);
		}
	}
	for (std::size_t index = 0; index < forwardWork.size(); ++index) {
		work.push_back({ averageEvaluation, [&, index] {
			const auto& [rasterFlags, kind] = forwardWork[index];
			const auto desc = clod::CLodHardwareRasterPipelineDesc(kind.first, rasterFlags, false, false, kind.second);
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
	if (!written.written.empty()) {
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
		work.push_back({ (std::max)(uint64_t{ 1 }, averageEvaluation / 4u), [&, index] {
			const uint32_t rasterFlags = coverageFlags[index / kPerBucket].first;
			const std::size_t kind = index % kPerBucket;
			ShaderInfoBundle info;
			try {
				if (kind < 3u) {
					const auto desc = kind == 2u ? clod::CLodHardwareRasterPipelineDesc(CLodRasterOutputKind::VirtualShadow, rasterFlags, false)
						: clod::CLodHardwareRasterPipelineDesc(CLodRasterOutputKind::VisibilityBuffer, rasterFlags, false, kind == 1u);
					if (desc.mesh) info.meshShader = ToShaderInfo(*desc.mesh);
					if (desc.pixel) info.pixelShader = ToShaderInfo(*desc.pixel);
					PrecompileDescription(desc, info);
				} else {
					const auto desc = clod::CLodSoftwareRasterPipelineDesc(rasterFlags,
						kind == 4u ? CLodRasterOutputKind::VirtualShadow : CLodRasterOutputKind::VisibilityBuffer);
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

// The ray tracing work over the written programs, planned before any compile (PlanRayTracing: the coverage dispatch and the
// provider resource sets written, the ray hit defines and the path tracer's unions made), then compiled in two parts that run
// beside the evaluation variants (PreprocessMaterialPrograms): the recorded ray passes and the terrain RVT's land-form bake
// (CompileRecordedRayPasses), and the path tracer's closest hits (CompilePathTraceHits), the longest compiles of a preprocess.
struct RayTracingPlan {
	std::array<std::vector<std::pair<std::wstring, std::wstring>>, 2> rayLeadings; // per BR_RAY_TRANSLUCENT_ROWS (D173)
	std::vector<br::render::PathTraceProgramUnion> pathTraceUnions;
};

RayTracingPlan PlanRayTracing(const ProviderRegistries& registries, const WrittenPrograms& programs, br::assets::ContentMaterialPrograms& result)
{
	RayTracingPlan plan;
	const auto& written = programs.written;
	// The coverage dispatch over the programmable coverage cases (OP6.3c): written as the set a runtime starts with, and every
	// recorded pipeline that traces CLod's BVH (CLodRtHitShader) compiled again with its defines ahead of its own, as the runtime
	// declares them (CLodRtHitDefines). No case: no dispatch, and those pipelines stay as recorded. The path tracer's library takes
	// the same defines first (below; PathTracePass.h MakePathTraceState).
	// D173: the ray hit defines end with BR_RAY_TRANSLUCENT_ROWS (BrMaterialRayHitDefines), whether any row is ray translucent, which
	// a launch's scene decides and changes at runtime: every recorded ray pass is compiled for both values, with or without a dispatch.
	std::string error;
	const auto coverageDispatch = br::render::WriteContentCoverageDispatch(programs.coverageCases, error);
	if (coverageDispatch) {
		result.coverageCases = coverageDispatch->cases.size();
		result.coverageDispatch = coverageDispatch->includePath;
	} else if (!error.empty()) {
		spdlog::error("Content material programs: no coverage dispatch: {}", error);
		result.derivedFailures.push_back("coverage dispatch: " + error);
	}
	auto& rayLeadings = plan.rayLeadings;
	for (std::size_t translucent = 0; translucent < rayLeadings.size(); ++translucent) {
		for (auto& define : br::render::BrMaterialRayHitDefines(coverageDispatch.get(), translucent != 0u))
			rayLeadings[translucent].emplace_back(std::move(define.name), std::move(define.value));
	}

	// The provider resource sets the written programs read (OP8.2, BrProviderResources.h): written as the set a runtime starts
	// with, so a warm launch declares them from its first graph and holds no program. The path tracer's library names their
	// resources (its slot file), after the coverage dispatch's defines, as the runtime compiles it (MakePathTraceState).
	// A launch seeds the sets its registered providers name (BrMaterialProgramSources' resource filter, OP9.7), so a launch with
	// fewer provider libraries declares fewer: the closest hits are compiled for each registry's sets (one library each).
	std::vector<std::vector<std::pair<std::wstring, std::wstring>>> pathTraceLeadings;
	std::vector<std::vector<std::string>> pathTraceUnions; // each library's sets: a program's hit only where its sets all are
	{
		std::string resourceError;
		if (!br::render::BrMaterialProgramSources().WriteResourceSet(written, resourceError)) {
			spdlog::error("Content material programs: the provider resource set was not written: {}", resourceError);
			result.derivedFailures.push_back("provider resource set: " + resourceError);
		}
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
		for (std::size_t i = 0; i < programs.pathTraceDefines.size(); ++i) {
			const bool covered = std::ranges::all_of(programs.pathTraceResources[i], [&](const std::string& set) {
				return std::ranges::find(pathTraceUnions[u], set) != pathTraceUnions[u].end(); });
			if (!covered) continue;
			programUnion.binDefines.push_back(programs.pathTraceDefines[i]);
			programUnion.proxy.push_back(programs.pathTraceProxy[i]);
			programUnion.transmits.push_back(programs.pathTraceTransmits[i]);
			programUnion.cost.push_back(i < programs.pathTraceBytes.size() ? programs.pathTraceBytes[i] : 1u);
		}
		if (programUnion.binDefines.empty()) continue;
		programUnion.leading = pathTraceLeadings[u];
		plan.pathTraceUnions.push_back(std::move(programUnion));
	}
	return plan;
}

// The recorded pipelines that trace CLod's BVH, compiled again with each ray hit variant's defines first (PlanRayTracing), and
// the terrain RVT's land-form bake.
void CompileRecordedRayPasses(const RayTracingPlan& plan, br::assets::ContentMaterialPrograms& result)
{
	for (const auto& rayLeading : plan.rayLeadings) {
		result.coverageRayBundles += PSOManager::GetInstance().PrecompileRecordedShaderBundlesWithLeadingDefines(rayLeading,
			[](const ShaderInfo& compute) { return br::render::CLodRtHitShader(compute.filename, compute.target); });
	}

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
void RecompileRecordedPasses(const IdentifiedPrograms& identified, const WrittenPrograms& programs, br::assets::ContentMaterialPrograms& result)
{
	// The displacement dispatch over the displacing programs (stage 4c2): written as the set a runtime starts with, and every
	// recorded displacing pass (a bundle with MATERIALS_DISPLACEMENT_DISPATCH) compiled again with it.
	std::string error;
	if (const auto dispatch = br::render::WriteContentDisplacementDispatch(programs.written, error)) {
		result.displacementCases = dispatch->cases.size();
		result.displacementDispatch = dispatch->includePath;
		br::assets::InitializeShaderArtifactCompiler();
		result.displacingBundles = PSOManager::GetInstance().PrecompileRecordedShaderBundlesWithDefine(
			br::render::kMaterialDisplacementDispatchDefine, dispatch->defineValue);
	} else {
		spdlog::warn("Content material programs: no displacement dispatch: {}", error);
	}

	// Known programs whose file was another generator's: a recorded pipeline that includes the old file (a contributor's
	// pass names its program's file and namespace; no program bin of the preprocess's covers it) compiled again with the new one,
	// so the runtime that registers the program again finds its pipelines compiled.
	std::map<std::pair<std::wstring, std::wstring>, std::wstring> renames;
	for (const PreprocessItem& item : identified.items) {
		if (item.identity == 0u || item.link.fileName.empty()) continue;
		const auto found = identified.programs.find(item.identity);
		if (found == identified.programs.end() || found->second.fileName == item.link.fileName) continue;
		const auto before = ::materials::evaluation::ProgramBinDefines(std::string(slab::mg::kProgramsIncludePrefix) + item.link.fileName, item.link.ns);
		const auto after = ::materials::evaluation::ProgramBinDefines(found->second.includePath,
			found->second.ns);
		for (std::size_t i = 0; i < before.size() && i < after.size(); ++i) {
			if (before[i].name != L"MATERIAL_PROGRAM_FILE" && before[i].name != L"MATERIAL_PROGRAM") continue;
			renames[{ before[i].name, before[i].value }] = after[i].value;
		}
		++result.renamedPrograms;
	}
	if (!renames.empty()) {
		br::assets::InitializeShaderArtifactCompiler();
		result.renamedBundles = PSOManager::GetInstance().PrecompileRecordedShaderBundlesRenamingDefines(renames);
	}
}

// The program-set archive (OP9.7): each written program with its source and the variants compiled for it, the generation and
// the provider registrations, beside the sets written above. A runtime of this build seeds from it.
void WriteProgramArchive(const ProviderRegistries& registries, const IdentifiedPrograms& identified, const WrittenPrograms& programs,
	br::assets::ContentMaterialPrograms& result)
{
	std::vector<::materials::ProgramSetEntry> archived;
	for (const auto& source : programs.written) {
		auto found = identified.entries.find(source.program.value);
		if (found == identified.entries.end()) continue;
		::materials::ProgramSetEntry entry = found->second;
		const bool displaces = ::materials::DisplacementCase(source) != 0u;
		entry.variants = ::materials::kProgramVariantRayHit | ::materials::kProgramVariantPathTrace;
		if (displaces) entry.variants |= ::materials::kProgramVariantReyes;
		if (identified.twoSided.contains(source.program.value)) entry.variants |= ::materials::kProgramVariantVoxel;
		if (identified.hostDebug.contains(source.program.value)) entry.variants |= ::materials::kProgramVariantDebug;
		if (identified.blended.contains(source.program.value) && !displaces) entry.variants |= ::materials::kProgramVariantForward;
		if (const auto c = identified.coverage.find(source.program.value); c != identified.coverage.end()) {
			if (!displaces) entry.variants |= ::materials::kProgramVariantCoverageBuckets;
			if (::materials::CoverageCase(*c->second, source) != 0u) entry.variants |= ::materials::kProgramVariantCoverageCase;
		}
		archived.push_back(std::move(entry));
	}
	std::vector<std::string> providerNames;
	for (const std::string& name : registries.front()->Names()) {
		const auto registration = registries.front()->Find(name);
		providerNames.push_back(std::format("{}@{}", name, registration ? registration->version : 0u));
	}
	std::string archiveError;
	result.archiveWritten = br::render::BrMaterialProgramSources().WriteProgramEntries(std::move(archived), identified.generation,
		std::move(providerNames), archiveError);
	if (!result.archiveWritten) {
		spdlog::error("Content material programs: the program-set archive was not written: {}", archiveError);
		result.derivedFailures.push_back("program-set archive: " + archiveError);
	}
}

} // namespace

br::assets::ContentMaterialPrograms br::assets::PreprocessMaterialPrograms(const MaterialProgramPreprocess& request)
{
	ContentMaterialPrograms result;
	result.content = request.content.size();

	// The providers, the modules' provider libraries among them (OP8.2: registered before anything compiles), as snapshots.
	ProviderRegistries registries = request.providers;
	if (registries.empty()) registries.push_back(br::render::ContentProgramProviders());

	const IdentifiedPrograms identified = IdentifyPrograms(request, registries, result);
	WrittenPrograms written = WritePrograms(identified, result);
	// The compiles in two lanes that share the workers (CT2): the path tracer's closest hits, the longest compiles, start at once
	// beside the evaluation variants and the raster pipelines (then the recorded ray passes), instead of after them; each lane
	// orders its own work longest first. Before, each phase waited for its slowest compile before the next began.
	const RayTracingPlan rayTracing = PlanRayTracing(registries, written, result);
	br::assets::InitializeShaderArtifactCompiler();
	br::assets::ContentMaterialPrograms pathTrace; // the closest hits' lane's counts and failures, merged below
	TaskSchedulerManager::GetInstance().RunTaskGroup("br::assets::PreprocessMaterialPrograms::Compile", [&](const auto& spawn) {
		spawn([&] { CompilePathTraceHits(rayTracing, pathTrace); });
		spawn([&] {
			CompileProgramVariants(written, result);
			CompileRecordedRayPasses(rayTracing, result);
		});
	});
	result.pathTraceHits += pathTrace.pathTraceHits;
	for (auto& failure : pathTrace.derivedFailures) result.derivedFailures.push_back(std::move(failure));
	RecompileRecordedPasses(identified, written, result);
	WriteProgramArchive(registries, identified, written, result);
	// Last, once the renames above read them: the compile manifest's lines that name another generator version's files, then the
	// files themselves.
	PSOManager::GetInstance().PruneRetiredRecordedShaderBundles();
	br::render::BrMaterialProgramSources().PruneRetired();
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
		std::format("; terrain RVT land bake: {} bundles compiled ({} as recorded)", terrainBakeBundles, terrainBakeBundlesRecorded);
}

std::string br::assets::RecordedShaderArtifacts::Describe() const
{
	return std::format("{} resolved; {} generated program sources restored from the archive; {} dropped because their program "
		"source was not archived (recorded by an older build); {} dropped because they no longer compile; {} switchable variants "
		"(deferred shading, CLod deep visibility resolve, terrain material evaluation), {} did not compile",
		resolved, restoredProgramSources, sourceNotArchived, failed, switchableVariants, switchableFailed);
}

std::shared_ptr<const slab::mg::ProviderRegistry> br::assets::ContentProgramProviderSnapshot()
{
	return br::render::ContentProgramProviders();
}

std::string br::assets::FinishShaderArtifactBatch(std::string_view batch)
{
	return br::shaderstore::FinishBatch(batch);
}
