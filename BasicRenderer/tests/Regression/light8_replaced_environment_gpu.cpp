// Review round 8, light-F1: an environment the renderer replaces or drops leaves its EnvironmentManager. Its prefiltered cubemap is
// let go, what its loads and prefilter hold (EnvironmentLife) no longer names it, and its index is given out again, but only once
// the runtime has retired what the GPU was past: frames in flight still read the index's entry.
// A cubemap that a finished load replaces is kept until the next frame's ReleaseUploadedWork: loads are applied after the frame's
// uploads are flushed, so that frame still samples the old one through the environment's entry. Freed at once, it hung the GPU.
// The dropped environment never finished loading, so it has no cubemap of its own.
// Drives the renderer's own SetEnvironmentInternal down the branch for a missing file, which loads nothing.
// GPU: creates a D3D12 device, buffers and two small cubemaps; dispatches and draws nothing.
// Returns 0 pass, 1 bug, 2 broken control or setup, 77 without a D3D12 device.
#include "pch.h"

#include "seq_renderer_settings.h" // tests/Regression: a Renderer with its settings and no window or graph

#include "Lighting/Environment/EnvironmentManager.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Scheduling/TbbTaskService.h"

#include <BasicRenderer/Assets/Texture.h>
#include <BasicRenderer/Scene/Environment.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadPolicyService.h>
#include <Render/Runtime/UploadPolicyServiceAccess.h>
#include <Resources/PixelBuffer.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace light8 {

// The renderer's private members the test needs. Access is not checked in an explicit instantiation's arguments.
struct ManagerTag { using Type = std::unique_ptr<EnvironmentManager> Renderer::*; friend Type Access(ManagerTag); };
struct CurrentTag { using Type = std::unique_ptr<Environment> Renderer::*; friend Type Access(CurrentTag); };
struct InfoTag { using Type = EnvironmentInfo Environment::*; friend Type Access(InfoTag); };
struct SetPrefilteredTag { using Type = void (Environment::*)(std::shared_ptr<TextureAsset>); friend Type Access(SetPrefilteredTag); };
struct GroupTag { using Type = std::shared_ptr<org::ResourceGroup> EnvironmentManager::*; friend Type Access(GroupTag); };
struct LifeTag { using Type = std::shared_ptr<EnvironmentLife> Environment::*; friend Type Access(LifeTag); };
struct SetEnvironmentTag { using Type = void (Renderer::*)(std::wstring); friend Type Access(SetEnvironmentTag); };
template<typename Tag, typename Tag::Type Member>
struct Expose { friend typename Tag::Type Access(Tag) { return Member; } };
template struct Expose<ManagerTag, &Renderer::m_pEnvironmentManager>;
template struct Expose<CurrentTag, &Renderer::m_currentEnvironment>;
template struct Expose<SetPrefilteredTag, &Environment::SetEnvironmentPrefilteredCubemap>;
template struct Expose<GroupTag, &EnvironmentManager::m_environmentPrefilteredCubemapGroup>;
template struct Expose<LifeTag, &Environment::m_life>;
template struct Expose<InfoTag, &Environment::m_environmentInfo>;
template struct Expose<SetEnvironmentTag, &Renderer::SetEnvironmentInternal>;

int Test() {
	_putenv_s("BASICRENDERER_VULKAN_VALIDATION", "0");
	_putenv_s("BASICRENDERER_RHI_BACKEND", "d3d12");
	auto& renderer = seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
	seq::Set<uint16_t>("reflectionCubemapResolution", uint16_t{ 64 });
	auto& devices = br::DeviceManager::GetInstance();
	devices.Initialize();
	if (devices.GetBackend() != rhi::Backend::D3D12) {
		std::printf("SKIPPED: no D3D12 device\n");
		return 77;
	}
	org::BufferBase::ScopedBackingMutation backingMutation;
	const auto runtime = org::Runtime::Create({ .device = devices.GetDevice(), .backend = devices.GetBackend(), .slots = 2u,
		.tasks = std::make_shared<br::TbbTaskService>() });
	runtime->Uploads()->Initialize();
	runtime->Uploads()->SetOwnerThread();
	const auto uploadPolicies = org::runtime::CreateDefaultUploadPolicyService(runtime->Uploads());
	uploadPolicies->Initialize();
	org::runtime::SetActiveUploadPolicyService(uploadPolicies.get());

	auto& manager = renderer.*Access(ManagerTag{});
	auto& current = renderer.*Access(CurrentTag{});
	manager = EnvironmentManager::CreateUnique(runtime->Uploads());
	current = manager->CreateEnvironment(L"light8 first", nullptr);
	const std::weak_ptr<org::PixelBuffer> cubemap = current->GetEnvironmentPrefilteredCubemap();
	const std::shared_ptr<EnvironmentLife> life = (*current).*Access(LifeTag{});
	const unsigned int slot = current->GetEnvironmentIndex();
	if (!seq::Control(!cubemap.expired() && slot == 0u && life && life->environment == current.get(),
		"the first environment holds slot 0 and its prefiltered cubemap")) return seq::kBroken;

	// No such file in the executable's textures/environment: the renderer drops the environment for the blank one.
	(renderer.*Access(SetEnvironmentTag{}))(L"light8 no such environment");
	seq::StartNextFrame(renderer);
	if (!seq::Control(current == nullptr, "the renderer dropped the environment")) return seq::kBroken;

	int result = seq::kPass;
	if (!cubemap.expired()) {
		std::printf("BUG light-F1: expected the dropped environment's prefiltered cubemap released, got it still held by the manager\n");
		result = seq::kBug;
	}
	if (life->environment != nullptr) {
		std::printf("BUG light-F1: expected no environment for unfinished work to find, got the destroyed one's address\n");
		result = seq::kBug;
	}
	const auto early = manager->CreateEnvironment(L"light8 early", nullptr);
	if (early->GetEnvironmentIndex() == slot) {
		std::printf("BUG light-F1: expected slot %u kept until the frames in flight retire, got it reused at once\n", slot);
		result = seq::kBug;
	}
	// Nothing was submitted, so every frame in flight is done: one call seals what was released, the next retires it.
	for (int i = 0; i < 4; ++i) runtime->Retire();
	org::TextureDescription blankDesc;
	blankDesc.contentLifetime = rhi::ContentLifetime::Persistent;
	blankDesc.channels = 4;
	blankDesc.isCubemap = true;
	blankDesc.format = rhi::Format::R8G8B8A8_UNorm;
	blankDesc.hasSRV = true;
	for (int face = 0; face < 6; ++face) blankDesc.imageDimensions.push_back({ .width = 16u, .height = 16u, .rowPitch = 64u, .slicePitch = 1024u });
	const auto blank = org::PixelBuffer::CreateShared(blankDesc);
	const auto next = manager->CreateEnvironment(L"light8 second", blank);
	// Frames sample the sky by this index before the source has loaded.
	if (const auto index = ((*next).*Access(InfoTag{})).cubeMapDescriptorIndex; index != blank->GetSRVInfo(0).slot.index) {
		std::printf("BUG light-sky: expected an environment without its source to name the blank cubemap %u, got descriptor %u\n",
			blank->GetSRVInfo(0).slot.index, index);
		result = seq::kBug;
	}
	if (next->GetEnvironmentIndex() != slot) {
		std::printf("BUG light-F1: expected the next environment in the freed slot %u, got slot %u\n", slot, next->GetEnvironmentIndex());
		result = seq::kBug;
	}
	// As ApplyEnvironmentSource and LoadCompressedPrefilteredCubemap replace it.
	auto& group = (*manager).*Access(GroupTag{});
	const std::weak_ptr<org::PixelBuffer> replaced = next->GetEnvironmentPrefilteredCubemap();
	group->RemoveResource(next->GetEnvironmentPrefilteredCubemap().get());
	((*next).*Access(SetPrefilteredTag{}))(TextureAsset::CreateFromImage(blank, org::Sampler::GetDefaultSampler(), "light8 loaded"));
	group->AddResource(blank);
	if (replaced.expired()) {
		std::printf("BUG light-replaced: expected the replaced prefiltered cubemap kept for the frame that still reads it, got it freed at once\n");
		result = seq::kBug;
	}
	manager->ReleaseUploadedWork();
	if (!replaced.expired()) {
		std::printf("BUG light-replaced: expected the replaced prefiltered cubemap released with the next frame, got it still held\n");
		result = seq::kBug;
	}
	return result;
}

} // namespace light8

int main() {
	return seq::Finish(&light8::Test); // Ends the process without the destructors: the renderer never started.
}
