#include "Integrations/CORTAO/BrCortao.h"

#include <DirectXMath.h>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"
#include "Integrations/BrModuleShaderRoots.h"
#include "PostProcessing/AmbientOcclusion/AmbientOcclusionSettings.h"
#include "PostProcessing/Upscaling/UpscalingManager.h"
#include "Render/PassExecutionContext.h"
#include "Runtime/Settings/SettingsManager.h"

namespace br::render {

	namespace {
		std::optional<org::cortao::Frame> ReadFrame(const org::IHostExecutionData* hostData) {
			const auto* update = hostData ? hostData->Get<UpdateContext>() : nullptr;
			if (update == nullptr || !update->hasPrimaryCamera) return std::nullopt;
			const auto& camera = update->primaryCamera.info;
			org::cortao::Frame frame;
			DirectX::XMStoreFloat4x4(&frame.view, camera.view);
			DirectX::XMStoreFloat4x4(&frame.viewInverse, camera.viewInverse);
			DirectX::XMStoreFloat4x4(&frame.jitteredProjection, camera.jitteredProjection);
			DirectX::XMStoreFloat4x4(&frame.projectionInverse, camera.projectionInverse);
			frame.zNear = camera.zNear;
			frame.renderSize = update->renderResolution;
			frame.frameNumber = update->frameNumber;
			frame.temporalAccumulation = UpscalingManager::GetInstance().GetCurrentUpscalingMode() != UpscalingMode::None;
			return frame;
		}
	}

	org::cortao::Options MakeBrCortaoOptions() {
		auto& settings = SettingsManager::GetInstance();
		org::cortao::Options options;
		if (auto* host = CLodModuleHost()) options.host = host;
		else options.host = &BrDefaultModuleHost();
		options.shaderDirectory = BrModuleShaderDirectory(org::cortao::kShaderPrefix);
		options.renderSize = settings.getSettingGetter<DirectX::XMUINT2>("renderResolution")();
		options.sampleCount = settings.getSettingGetter<uint32_t>(br::ambient_occlusion::CortaoSampleCountSettingName)();
		options.linearDepth = std::string(Builtin::PrimaryCamera::LinearDepthMap);
		options.normals = std::string(Builtin::Surface::NormalRoughness);
		options.frame = ReadFrame;
		options.parameters = br::ambient_occlusion::ReadCortaoParameters;
		return options;
	}

} // namespace br::render
