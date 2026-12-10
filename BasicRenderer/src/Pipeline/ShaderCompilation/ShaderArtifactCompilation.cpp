#include <BasicRenderer/Assets/ShaderArtifactCompilation.h>

#include <format>

#include "Pipeline/PipelineState/PSOManager.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Pipeline/ShaderVariantRequestService.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodRasterPipelines.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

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
		const auto desc = materials::evaluation::ProgramPipelineDesc(static_cast<uint64_t>(key), br::render::BrMaterialEvaluationProgramDefines(key));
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
