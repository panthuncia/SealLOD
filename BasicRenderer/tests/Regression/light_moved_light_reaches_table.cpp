// A light that casts no shadow and is moved or turned is lit from its new place: the light table the renderer publishes
// (LightManager::CaptureTableImages) holds the position and direction its world matrix has, as it does for a shadow caster.
// Drives the renderer's own per-frame sync (Renderer::RunRenderResourceSyncStage) on lights made as scene ingestion makes them
// (SceneEntityMaterializationService.cpp, SyncLightDerivedState).
// GPU: creates a D3D12 device and buffers; dispatches and draws nothing.
// Returns 0 pass, 1 bug, 2 broken control or setup, 77 without a D3D12 device.
#include "pch.h"

#include "seq_renderer_settings.h" // tests/Regression: a Renderer with its settings and no window or graph

#include "Lighting/Lights/LightManager.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Scheduling/TbbTaskService.h"
#include "Scene/ECS/RendererECSManager.h"
#include "Scene/Objects/ObjectManager.h"

#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadPolicyService.h>
#include <Render/Runtime/UploadPolicyServiceAccess.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

namespace light_test {

// The renderer's private members the test needs. Access is not checked in an explicit instantiation's arguments.
struct SyncStageTag { using Type = void (Renderer::*)(); friend Type Access(SyncStageTag); };
struct LightsTag { using Type = std::unique_ptr<LightManager> Renderer::*; friend Type Access(LightsTag); };
struct ObjectsTag { using Type = std::unique_ptr<ObjectManager> Renderer::*; friend Type Access(ObjectsTag); };
template<typename Tag, typename Tag::Type Member>
struct Expose { friend typename Tag::Type Access(Tag) { return Member; } };
template struct Expose<SyncStageTag, &Renderer::RunRenderResourceSyncStage>;
template struct Expose<LightsTag, &Renderer::m_pLightManager>;
template struct Expose<ObjectsTag, &Renderer::m_pObjectManager>;

constexpr float kTolerance = 1.0e-4f;

flecs::entity MakeLight(LightManager& lights, Components::LightType type, bool castsShadow) {
	LightInfo info{};
	info.type = static_cast<unsigned int>(type);
	info.posWorldSpace = DirectX::XMVectorSet(1.0f, 2.0f, 3.0f, 1.0f);
	info.dirWorldSpace = DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
	info.color = DirectX::XMVectorSet(1.0f, 1.0f, 1.0f, 10.0f);
	info.range = 20.0f;
	info.shadowCaster = castsShadow ? 1u : 0u;
	flecs::entity entity = RendererECSManager::GetInstance().GetWorld().entity();
	const AddLightReturn added = lights.AddLight(&info, entity.id());
	entity.set<Components::LightViewInfo>(added.lightViewInfo);
	entity.set<Components::Light>(Components::Light(type, DirectX::XMFLOAT3(1.0f, 1.0f, 1.0f), info.range, info));
	entity.set<Components::Matrix>(Components::Matrix(DirectX::XMMatrixTranslation(1.0f, 2.0f, 3.0f)));
	entity.add<Components::Active>();
	return entity;
}

// The light's row in the table the renderer publishes.
bool Row(const LightManager& lights, flecs::entity entity, LightInfo& row) {
	const auto images = lights.CaptureTableImages();
	const size_t offset = size_t{ entity.get<Components::LightViewInfo>().lightBufferIndex } * sizeof(LightInfo);
	if (images.empty() || !images[0] || images[0]->size() < offset + sizeof(LightInfo)) return false;
	std::memcpy(&row, images[0]->data() + offset, sizeof(LightInfo));
	return true;
}

bool Near(DirectX::FXMVECTOR value, float x, float y, float z) {
	return std::fabs(DirectX::XMVectorGetX(value) - x) < kTolerance && std::fabs(DirectX::XMVectorGetY(value) - y) < kTolerance &&
		std::fabs(DirectX::XMVectorGetZ(value) - z) < kTolerance;
}

int Test() {
	_putenv_s("BASICRENDERER_VULKAN_VALIDATION", "0");
	_putenv_s("BASICRENDERER_RHI_BACKEND", "d3d12");
	auto& renderer = seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
	auto& devices = br::DeviceManager::GetInstance();
	devices.Initialize();
	if (devices.GetBackend() != rhi::Backend::D3D12) {
		std::printf("SKIPPED: no D3D12 device\n");
		return 77;
	}
	RendererECSManager::GetInstance().Initialize();
	org::BufferBase::ScopedBackingMutation backingMutation;
	const auto runtime = org::Runtime::Create({ .device = devices.GetDevice(), .backend = devices.GetBackend(), .slots = 2u,
		.tasks = std::make_shared<br::TbbTaskService>() });
	// The light buffers upload through these, as after Renderer::Initialize.
	runtime->Uploads()->Initialize();
	runtime->Uploads()->SetOwnerThread();
	const auto uploadPolicies = org::runtime::CreateDefaultUploadPolicyService(runtime->Uploads());
	uploadPolicies->Initialize();
	org::runtime::SetActiveUploadPolicyService(uploadPolicies.get());
	br::TaskSchedulerManager::GetInstance().Initialize();
	renderer.*Access(LightsTag{}) = LightManager::CreateUnique();
	renderer.*Access(ObjectsTag{}) = ObjectManager::CreateUnique();
	LightManager& lights = *(renderer.*Access(LightsTag{}));
	const auto sync = [&] { (renderer.*Access(SyncStageTag{}))(); };

	const flecs::entity caster = MakeLight(lights, Components::LightType::Point, true);
	const flecs::entity plain = MakeLight(lights, Components::LightType::Point, false);
	const flecs::entity sun = MakeLight(lights, Components::LightType::Directional, false);
	sync();
	LightInfo casterRow{}, plainRow{}, sunRow{};
	const auto read = [&] { return Row(lights, caster, casterRow) && Row(lights, plain, plainRow) && Row(lights, sun, sunRow); };
	if (!seq::Control(read() && Near(casterRow.posWorldSpace, 1.0f, 2.0f, 3.0f) && Near(plainRow.posWorldSpace, 1.0f, 2.0f, 3.0f)
			&& Near(sunRow.dirWorldSpace, 0.0f, 0.0f, 1.0f), "each light's row holds where it was made"))
		return seq::kBroken;

	const unsigned int plainGeneration = plainRow.generation;

	// Lights that did not change publish nothing, however many frames pass.
	const uint64_t atRest = lights.GetPublicationRevision();
	sync();
	int result = seq::kPass;
	if (lights.GetPublicationRevision() != atRest) {
		std::printf("BUG light-1: a frame in which no light changed: expected publication revision %llu, got %llu\n",
			static_cast<unsigned long long>(atRest), static_cast<unsigned long long>(lights.GetPublicationRevision()));
		result = seq::kBug;
	}

	// What scene ingestion writes when a light moves (to (5, 2, 3)) or turns (a quarter turn about Y: +Z becomes +X).
	caster.set<Components::Matrix>(Components::Matrix(DirectX::XMMatrixTranslation(5.0f, 2.0f, 3.0f)));
	plain.set<Components::Matrix>(Components::Matrix(DirectX::XMMatrixTranslation(5.0f, 2.0f, 3.0f)));
	sun.set<Components::Matrix>(Components::Matrix(DirectX::XMMatrixRotationY(DirectX::XM_PIDIV2)));
	sync();
	if (!seq::Control(read() && Near(casterRow.posWorldSpace, 5.0f, 2.0f, 3.0f), "the row of a moved shadow caster holds its new position"))
		return seq::kBroken;

	if (lights.GetPublicationRevision() == atRest) {
		std::printf("BUG light-1: lights moved, but the publication revision stayed %llu\n", static_cast<unsigned long long>(atRest));
		result = seq::kBug;
	}
	if (plainRow.generation != plainGeneration) {
		std::printf("BUG light-1: a moved light is the same light to the temporal passes: expected generation %u, got %u\n",
			plainGeneration, plainRow.generation);
		result = seq::kBug;
	}
	if (!Near(plainRow.posWorldSpace, 5.0f, 2.0f, 3.0f)) {
		std::printf("BUG light-1: moved point light without shadows: expected its row at (5, 2, 3), got (%g, %g, %g)\n",
			DirectX::XMVectorGetX(plainRow.posWorldSpace), DirectX::XMVectorGetY(plainRow.posWorldSpace), DirectX::XMVectorGetZ(plainRow.posWorldSpace));
		result = seq::kBug;
	}
	if (!Near(sunRow.dirWorldSpace, 1.0f, 0.0f, 0.0f)) {
		std::printf("BUG light-1: turned directional light without shadows: expected its row's direction (1, 0, 0), got (%g, %g, %g)\n",
			DirectX::XMVectorGetX(sunRow.dirWorldSpace), DirectX::XMVectorGetY(sunRow.dirWorldSpace), DirectX::XMVectorGetZ(sunRow.dirWorldSpace));
		result = seq::kBug;
	}
	return result;
}

} // namespace light_test

int main() {
	return seq::Finish(&light_test::Test); // Ends the process without the destructors: the renderer never started.
}
