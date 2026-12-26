// FSR is told the jitter the frame was rendered with, in its own sign (GPU: creates a D3D12 device and a command list; submits
// nothing).
// Where the expected sign comes from: ffx_fsr3upscaler_upsample.h takes "iSrcInputPos + 0.5 - Jitter()" as a rendered pixel's
// unjittered position, so the offset is how far the image moved, in pixels, x right and y down. The SDK's documentation
// (super-resolution-upscaler.md, Camera jitter) moves the projection by (2x / width, -2y / height) for the offset (x, y).
// The renderer moves its projection by the same expression of Camera::jitterPixelSpace (RendererSceneSync.cpp, CameraSync), so
// the offset is jitterPixelSpace itself. The SDK's sample passes the negated offset because it moves its projection the other way.
// The FidelityFX module is the test's own (layout_fake_ffx_module.cpp), named amd_fidelityfx_dx12.dll beside this executable.
// Returns 0 pass, 1 bug, 2 broken control or setup, 77 skipped.
#include "pch.h"

#include "PostProcessing/Upscaling/UpscalingManager.h"
#include "Resources/PixelBuffer.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"

#include <cstdio>
#include <cstdlib>
#include <exception>

namespace {

constexpr int kPass = 0, kBug = 1, kBroken = 2, kSkip = 77;

bool Control(bool holds, const char* what) {
	std::printf(holds ? "CONTROL ok: %s\n" : "CONTROL BROKEN: %s\n", what);
	std::fflush(stdout);
	return holds;
}

std::shared_ptr<org::PixelBuffer> Describe(uint32_t width, uint32_t height) {
	org::TextureDescription desc;
	desc.contentLifetime = rhi::ContentLifetime::Transient;
	desc.channels = 4;
	desc.format = rhi::Format::R16G16B16A16_Float;
	desc.hasSRV = true;
	desc.imageDimensions.emplace_back(width, height, 0, 0);
	return org::PixelBuffer::CreateSharedUnmaterialized(desc);
}

int Evaluate(DeviceManager& devices, UpscalingManager& manager) {
	auto configuration = manager.Prepare(UpscalerRequest{ .mode = UpscalingMode::FSR3, .quality = UpscaleQualityMode::Performance,
		.output = DirectX::XMUINT2{128, 128} });
	if (!Control(configuration && configuration->Effective() == UpscalingMode::FSR3, "an FSR configuration was made")) return kBroken;
	const auto render = configuration->RenderResolution();

	auto device = devices.GetDevice();
	rhi::CommandAllocatorPtr allocator;
	rhi::CommandListPtr list;
	if (!Control(!rhi::Failed(device.CreateCommandAllocator(rhi::QueueKind::Graphics, allocator))
			&& !rhi::Failed(device.CreateCommandList(rhi::QueueKind::Graphics, allocator.Get(), list)), "a command list"))
		return kBroken;
	const auto low = Describe(render.x, render.y), high = Describe(128, 128);
	UpscalingInputs inputs{};
	inputs.color.description = low.get();
	inputs.depth.description = low.get();
	inputs.motionVectors.description = low.get();
	inputs.output.description = high.get();

	Components::Camera camera{};
	camera.fov = 1.0f;
	camera.zNear = 0.1f;
	camera.zFar = 100.0f;
	camera.jitterPixelSpace = { 0.25f, -0.375f };
	camera.jitterNDC = { 2.0f * camera.jitterPixelSpace.x / render.x, -2.0f * camera.jitterPixelSpace.y / render.y };
	auto commands = list.Get();
	const bool written = manager.Evaluate(*configuration, commands, &camera, 1, 1.0 / 60.0, inputs);
	list->End();

	const HMODULE module = GetModuleHandleW(L"amd_fidelityfx_dx12.dll");
	const auto lastUpscale = module ? reinterpret_cast<uint32_t (*)(float*)>(GetProcAddress(module, "layout_LastUpscale")) : nullptr;
	float last[4]{};
	if (!Control(lastUpscale && written && lastUpscale(last) == 1u, "one FSR dispatch reached the test's module")) return kBroken;
	// The renderer's motion is current minus previous NDC; FSR's is previous minus current in pixels, y down.
	if (!Control(last[2] == -0.5f * render.x && last[3] == 0.5f * render.y, "the motion vector scale turns NDC change into FSR's pixels"))
		return kBroken;

	// How far the projection moved the image, in pixels: x right, y down.
	const float movedX = 0.5f * camera.jitterNDC.x * render.x, movedY = -0.5f * camera.jitterNDC.y * render.y;
	if (std::abs(last[0] - movedX) > 1.0e-5f || std::abs(last[1] - movedY) > 1.0e-5f) {
		std::printf("BUG layout-1: expected FSR's jitter offset (%g, %g), what the projection moved the image by, got (%g, %g)\n", movedX, movedY,
			last[0], last[1]);
		return kBug;
	}
	std::printf("PASS\n");
	return kPass;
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
		return kSkip;
	}
	auto& manager = UpscalingManager::GetInstance();
	// Every outcome shuts the manager down: that joins its preparation thread.
	const int result = Evaluate(devices, manager);
	manager.Shutdown();
	devices.Cleanup();
	return result;
}

} // namespace

int main() {
	int result = kBroken;
	try {
		result = Test();
	} catch (const std::exception& e) {
		std::printf("CONTROL BROKEN: exception: %s\n", e.what());
	}
	std::fflush(stdout);
	return result;
}
