// bruse-F1 (GPU: creates a D3D12 device and a command list; submits nothing). FSR keeps its history unless the dispatch sets `reset`
// ("indicates the camera has moved discontinuously", ffx_upscale.h). UpscalingManager.h: RequestHistoryReset "Discards temporal
// history on the next evaluation", one evaluation. So of several evaluations in a row only the first may reset.
// bruse-F8, on the same objects: Evaluate returns false when nothing wrote the output, which the pass then clears, so it must
// for a failed dispatch. The next dispatch starts the history again.
// The FidelityFX module is the test's fake (bruse_FakeFfxModule.cpp), named amd_fidelityfx_dx12.dll beside this executable, which the
// loader finds first. It records what the renderer passes.
#include "pch.h"

#include "PostProcessing/Upscaling/UpscalingManager.h"
#include "Resources/PixelBuffer.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"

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

int Test() {
	_putenv_s("BASICRENDERER_VULKAN_VALIDATION", "0"); // no debug layer needed
	_putenv_s("BASICRENDERER_DISABLE_UPSCALING", "0");
	_putenv_s("BASICRENDERER_RHI_BACKEND", "d3d12");
	auto& settings = SettingsManager::GetInstance();
	settings.registerSetting<uint8_t>("numFramesInFlight", 2);
	settings.registerSetting<rhi::Backend>("rhiBackend", rhi::Backend::D3D12);
	settings.registerSetting<bool>("enableStreamline", false);
	settings.registerSetting<DirectX::XMUINT2>("renderResolution", DirectX::XMUINT2{64, 64});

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
			.output = DirectX::XMUINT2{128, 128} });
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
		Components::Camera camera{};
		camera.fov = 1.0f;
		camera.zNear = 0.1f;
		camera.zFar = 100.0f;
		auto commands = list.Get();
		constexpr uint32_t kEvaluations = 5;
		bool written = true;
		for (uint32_t frame = 1; frame <= kEvaluations; ++frame)
			written &= manager.Evaluate(*configuration, commands, &camera, frame, 1.0 / 60.0, inputs);

		const HMODULE module = GetModuleHandleW(L"amd_fidelityfx_dx12.dll");
		const auto dispatches = module ? reinterpret_cast<uint32_t (*)()>(GetProcAddress(module, "bruse_FakeFfxDispatches")) : nullptr;
		const auto resets = module ? reinterpret_cast<uint32_t (*)()>(GetProcAddress(module, "bruse_FakeFfxResets")) : nullptr;
		const auto failNext = module ? reinterpret_cast<void (*)()>(GetProcAddress(module, "bruse_FakeFfxFailNext")) : nullptr;
		if (!bruse::Control(dispatches && resets && failNext, "the renderer loaded the fake FidelityFX module")
			|| !bruse::Control(dispatches() == kEvaluations, "each evaluation dispatched FSR once")
			|| !bruse::Control(written, "each evaluation reported a written output")
			|| !bruse::Control(resets() >= 1, "the first evaluation reset the history")) {
			return bruse::kBroken;
		}
		if (resets() != 1) {
			std::printf("BUG F1: expected 1 history reset in %u FSR evaluations, got %u\n", kEvaluations, resets());
			return bruse::kBug;
		}
		failNext();
		if (manager.Evaluate(*configuration, commands, &camera, kEvaluations + 1, 1.0 / 60.0, inputs)) {
			std::printf("BUG F8: expected Evaluate to report that a failed FSR dispatch wrote nothing, got true\n");
			return bruse::kBug;
		}
		if (!manager.Evaluate(*configuration, commands, &camera, kEvaluations + 2, 1.0 / 60.0, inputs) || resets() != 2) {
			std::printf("BUG F8: expected the dispatch after a failed one to run and reset the history (2 resets), got %u resets\n", resets());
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
