#include <BasicRenderer/Assets/ShaderArtifactCompilation.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <map>
#include <mutex>
#include <unordered_set>

#include <BasicRenderer/Assets/MaterialDescription.h>
#include <SlabCore/MaterialHlsl.h>

#include "Pipeline/PipelineState/PSOManager.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Pipeline/ShaderVariantRequestService.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodRasterPipelines.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"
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
		const auto key = normalized.materialCompileFlags;
		const auto desc = ::materials::evaluation::ProgramPipelineDesc(static_cast<uint64_t>(key), br::render::BrMaterialEvaluationProgramDefines(key));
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
	return result;
}

br::assets::ContentMaterialPrograms br::assets::PrecompileContentMaterialPrograms(
	std::span<const std::shared_ptr<const MaterialDescription>> descriptions)
{
	ContentMaterialPrograms result;
	// The descriptions to try: each once (content shares descriptions widely), and with a normal texture also its
	// reconstructed-Z twin.
	std::vector<std::shared_ptr<const MaterialDescription>> tried;
	{
		std::unordered_set<const MaterialDescription*> seen;
		for (const auto& description : descriptions) {
			if (!description || !seen.insert(description.get()).second) continue;
			tried.push_back(description);
			const auto& normal = description->normal;
			const bool hasNormal = normal.texture != nullptr || !normal.sourcePath.empty();
			const bool reconstructed = normal.channels.size() >= 3u && normal.channels[0] == 0u && normal.channels[1] == 1u &&
				normal.channels[2] == 4u;
			if (hasNormal && !reconstructed) {
				auto twin = std::make_shared<MaterialDescription>(*description);
				twin->normal.channels = { 0u, 1u, 4u };
				tried.push_back(std::move(twin));
			}
		}
	}
	result.descriptions = tried.size();

	// Convert and compile in parallel; keep one generated file per program.
	std::mutex mutex;
	std::map<uint64_t, slab::mg::GeneratedProgram> programs;
	std::atomic<std::size_t> gaps{ 0 }, failed{ 0 };
	TaskSchedulerManager::GetInstance().ParallelFor("br::assets::PrecompileContentMaterialPrograms::Compile", tried.size(),
		[&](std::size_t index) {
			const auto converted = br::materials::BuildMaterialDescriptionGraph(*tried[index]);
			if (!converted.Covered()) {
				gaps.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			const auto compiled = slab::mg::CompileMaterial(converted.graph, br::render::ContentProgramProviders(),
				br::render::ContentProgramOptions());
			if (!compiled.Ok() || slab::mg::HasErrors(compiled.diagnostics) || !compiled.program || !compiled.program->fitted) {
				failed.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			{
				std::scoped_lock lock(mutex);
				if (programs.contains(compiled.program->hash.value)) return;
			}
			auto source = slab::mg::GenerateProgramHlsl(*compiled.program, br::render::ContentProgramProviders());
			if (!source.ok) {
				failed.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			std::scoped_lock lock(mutex);
			programs.emplace(compiled.program->hash.value, std::move(source));
		});
	result.gaps = gaps.load();
	result.failed = failed.load();

	// Each program's evaluation shader, as the program bin's pipeline compiles it (RequestBrMaterialEvaluationProgram): the
	// renderer's base defines, then the program's.
	std::vector<std::vector<org::modules::PipelineShaderDefine>> defines;
	std::vector<std::string> names;
	std::vector<slab::mg::GeneratedProgram> written;
	for (const auto& [hash, source] : programs) {
		std::string error;
		auto programDefines = br::render::WriteContentProgramSource(source, error);
		if (programDefines.empty()) {
			++result.unwritten;
			spdlog::warn("Content material programs: {} not compiled: {}", source.fileName, error);
			continue;
		}
		std::vector<org::modules::PipelineShaderDefine> all;
		for (const auto& define : PSOManager::GetInstance().GetShaderDefines(0, MaterialCompileFlags::MaterialCompileNone))
			all.push_back({ define.Name ? define.Name : L"", define.Value ? define.Value : L"" });
		for (auto& define : programDefines) all.push_back(std::move(define));
		// A displacing program's Reyes fetch variant (stage 4c2: made at bind, BrMaterialPrograms.h), as BrMaterialProgramDefines
		// adds it.
		if (br::render::BrMaterialDisplacementCase(source) != 0u) {
			auto reyes = all;
			reyes.push_back({ L"PSO_CLOD_REYES_PATCH", L"1" });
			defines.push_back(std::move(reyes));
			names.push_back(source.fileName + " (Reyes)");
			++result.reyesVariants;
		}
		defines.push_back(std::move(all));
		names.push_back(source.fileName);
		written.push_back(source);
	}
	result.programs = defines.size() - result.reyesVariants;
	if (!defines.empty()) InitializeShaderArtifactCompiler();
	TaskSchedulerManager::GetInstance().ParallelFor("br::assets::PrecompileContentMaterialPrograms::Shaders", defines.size(),
		[&](std::size_t index) {
			const auto desc = ::materials::evaluation::ProgramPipelineDesc(br::render::kMaterialProgramBinFlag, defines[index]);
			ShaderInfoBundle info;
			info.computeShader = ToShaderInfo(desc.shader);
			const auto start = std::chrono::steady_clock::now();
			PrecompileDescription(desc, info);
			// The slowest program's resolve, a compile on a store miss (Materials_Cutover.md stage 4f, P2).
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			std::scoped_lock lock(mutex);
			if (ms > result.slowestMs) {
				result.slowestMs = ms;
				result.slowest = names[index];
			}
		});

	// The displacement dispatch over the displacing programs (stage 4c2): written as the set a runtime starts with, and every
	// recorded displacing pass (a bundle with MATERIALS_DISPLACEMENT_DISPATCH) compiled again with it.
	std::string error;
	if (const auto dispatch = br::render::WriteContentDisplacementDispatch(written, error)) {
		result.displacementCases = dispatch->cases.size();
		result.displacementDispatch = dispatch->includePath;
		InitializeShaderArtifactCompiler();
		result.displacingBundles = PSOManager::GetInstance().PrecompileRecordedShaderBundlesWithDefine(
			br::render::kMaterialDisplacementDispatchDefine, dispatch->defineValue);
	} else {
		spdlog::warn("Content material programs: no displacement dispatch: {}", error);
	}
	return result;
}

std::string br::assets::ContentMaterialPrograms::Describe() const
{
	return std::format("{} descriptions tried, {} programs compiled ({} Reyes variants); {} not covered (gaps), {} did not compile, {} not "
		"written; slowest program {:.0f} ms ({}); displacement dispatch {} over {} programs, {} displacing pass bundles compiled with it",
		descriptions, programs, reyesVariants, gaps, failed, unwritten, slowestMs, slowest.empty() ? "none" : slowest,
		displacementDispatch.empty() ? "none" : displacementDispatch, displacementCases, displacingBundles);
}

std::string br::assets::RecordedShaderArtifacts::Describe() const
{
	return std::format("{} resolved; {} generated program sources restored from the archive; {} dropped because their program "
		"source was not archived (recorded by an older build); {} dropped because they no longer compile",
		resolved, restoredProgramSources, sourceNotArchived, failed);
}

std::string br::assets::FinishShaderArtifactBatch(std::string_view batch)
{
	return br::shaderstore::FinishBatch(batch);
}
