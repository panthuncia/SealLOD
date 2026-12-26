// GPU: creates a D3D12 device and a command list; submits nothing.
// A camera that moves to a far place in one frame has nothing in common with the upscaler's history, so that frame's FSR dispatch
// must ask for a reset (ffx_upscale.h: "indicates the camera has moved discontinuously"). A flying camera must not: its history
// is good, and a change of the field of view is no cut either. The renderer finds a long step by itself (AdvanceCameraHistory); a host
// asks for a cut to a near place (Scene::RequestHistoryReset raises Camera::historySerial).
// The FidelityFX module is the fake of tests/Regression/bruse_FakeFfxModule.cpp, beside this executable.
#include "pch.h"

#include "PostProcessing/Upscaling/UpscalingManager.h"
#include "Resources/PixelBuffer.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Scene/Views/CameraHistory.h"

#include "bruse_test_support.h"

#include <cstdlib>

namespace {

std::shared_ptr<org::PixelBuffer> Describe(uint32_t width, uint32_t height) {
	org::TextureDescription desc;
	desc.contentLifetime = rhi::ContentLifetime::Transient;
	desc.channels = 4;
	desc.format = rhi::Format::R16G16B16A16_Float;
	desc.hasSRV = true;
	desc.imageDimensions.emplace_back(width, height, 0, 0);
	return org::PixelBuffer::CreateSharedUnmaterialized(desc);
}

// The scene's camera, as ingestion hands it to the renderer.
Components::Camera SceneCamera(float fov, uint32_t historySerial) {
	Components::Camera camera{};
	camera.fov = fov;
	camera.zNear = 0.1f;
	camera.zFar = 100000.0f;
	camera.info.unjitteredProjection = DirectX::XMMatrixPerspectiveFovRH(fov, 1.0f, 100000.0f, 0.1f); // reversed depth
	camera.historySerial = historySerial;
	return camera;
}

int Test() {
	_putenv_s("BASICRENDERER_VULKAN_VALIDATION", "0"); // no debug layer needed
	_putenv_s("BASICRENDERER_DISABLE_UPSCALING", "0");
	_putenv_s("BASICRENDERER_RHI_BACKEND", "d3d12");
	auto& settings = SettingsManager::GetInstance();
	settings.registerSetting<uint8_t>("numFramesInFlight", 2);
	settings.registerSetting<rhi::Backend>("rhiBackend", rhi::Backend::D3D12);
	settings.registerSetting<bool>("enableStreamline", false);
	settings.registerSetting<DirectX::XMUINT2>("renderResolution", DirectX::XMUINT2{ 64, 64 });

	auto& devices = DeviceManager::GetInstance();
	devices.Initialize();
	if (devices.GetBackend() != rhi::Backend::D3D12) {
		std::printf("SKIPPED: no D3D12 device\n");
		return bruse::kSkip;
	}

	auto& manager = UpscalingManager::GetInstance();
	// Its objects go before the shutdown below, which every outcome reaches (it joins the manager's preparation thread).
	const auto evaluate = [&]() -> int {
		auto configuration = manager.Prepare(UpscalerRequest{ .mode = UpscalingMode::FSR3, .quality = UpscaleQualityMode::Performance,
			.output = DirectX::XMUINT2{ 128, 128 } });
		if (!bruse::Control(configuration && configuration->Effective() == UpscalingMode::FSR3, "an FSR configuration was made"))
			return bruse::kBroken;

		auto device = devices.GetDevice();
		rhi::CommandAllocatorPtr allocator;
		rhi::CommandListPtr list;
		if (!bruse::Control(!rhi::Failed(device.CreateCommandAllocator(rhi::QueueKind::Graphics, allocator))
				&& !rhi::Failed(device.CreateCommandList(rhi::QueueKind::Graphics, allocator.Get(), list)), "a command list"))
			return bruse::kBroken;
		const auto low = Describe(64, 64), high = Describe(128, 128);
		UpscalingInputs inputs{};
		inputs.color.description = low.get();
		inputs.depth.description = low.get();
		inputs.motionVectors.description = low.get();
		inputs.output.description = high.get();
		auto commands = list.Get();
		uint32_t frame = 0;
		// The renderer's camera over the frames, as ingestion and the camera sync advance it.
		Components::Camera camera{};
		const auto step = [&](float x, float fov = 1.0f, uint32_t historySerial = 0) {
			camera = br::render::KeepCameraHistory(SceneCamera(fov, historySerial), camera);
			const auto projection = camera.info.unjitteredProjection;
			br::render::AdvanceCameraHistory(camera, DirectX::XMMatrixTranslation(-x, 0.0f, 0.0f), DirectX::XMMatrixTranslation(x, 0.0f, 0.0f),
				projection, projection);
			return manager.Evaluate(*configuration, commands, &camera, ++frame, 1.0 / 60.0, inputs);
		};

		// A flight of 40 units a frame (2400 a second), after the first frame.
		constexpr float kStep = 40.0f;
		constexpr uint32_t kFlightFrames = 4;
		bool written = step(0.0f);
		for (uint32_t i = 1; i <= kFlightFrames; ++i)
			written &= step(kStep * static_cast<float>(i));

		const HMODULE module = GetModuleHandleW(L"amd_fidelityfx_dx12.dll");
		const auto dispatches = module ? reinterpret_cast<uint32_t (*)()>(GetProcAddress(module, "bruse_FakeFfxDispatches")) : nullptr;
		const auto resets = module ? reinterpret_cast<uint32_t (*)()>(GetProcAddress(module, "bruse_FakeFfxResets")) : nullptr;
		if (!bruse::Control(dispatches && resets, "the renderer loaded the fake FidelityFX module")
			|| !bruse::Control(written && dispatches() == frame, "each frame dispatched FSR once")
			|| !bruse::Control(resets() == 1u, "the first frame reset the history and the flight kept it")) {
			return bruse::kBroken;
		}

		// The cut: 100000 units in one frame.
		constexpr float kPlace = kStep * static_cast<float>(kFlightFrames), kFar = kPlace + 100000.0f;
		if (!bruse::Control(step(kFar) && dispatches() == frame, "the cut's frame dispatched FSR")) return bruse::kBroken;
		if (resets() != 2u) {
			std::printf("BUG flight-2: expected the frame that moved the camera 100000 units to reset the FSR history (2 resets), got %u\n", resets());
			return bruse::kBug;
		}
		// Standing at the new place, then zooming there: the history that starts there is kept.
		if (!step(kFar) || !step(kFar, 0.5f) || resets() != 2u) {
			std::printf("BUG flight-2: expected the frames after the cut, one of them with half the field of view, to keep the history (2 resets), got %u\n",
				resets());
			return bruse::kBug;
		}
		// A cut to a near place, which the host asks for, and the frame after it.
		if (!step(kFar + 5.0f, 0.5f, 1u) || resets() != 3u) {
			std::printf("BUG flight-2: expected a requested cut over 5 units to reset the FSR history (3 resets), got %u\n", resets());
			return bruse::kBug;
		}
		if (!step(kFar + 5.0f, 0.5f, 1u) || resets() != 3u) {
			std::printf("BUG flight-2: expected one request to reset one frame's history (3 resets), got %u\n", resets());
			return bruse::kBug;
		}
		list->End();
		return bruse::kPass;
	};
	const int result = evaluate();
	manager.Shutdown();
	devices.Cleanup();
	return result;
}

} // namespace

int main() { return bruse::Run(&Test); }
