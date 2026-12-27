// ObjectManager reports the shadow casters of static placements when they are published, hidden, shown and removed
// (SetStaticShadowChangeCallback): world spheres around them with their displacement, and the draw set version that has the change.
// Expected spheres follow from the placement: the mesh's sphere moved by the transform, its radius times the scale, plus the
// template's displacement times the scale.
// Creates a D3D12 device, because the object manager owns buffers; dispatches and draws nothing.
// Returns 0 pass, 1 bug, 2 broken control or setup, 77 without a D3D12 device.
#include "pch.h"

#include "seq_renderer_settings.h" // tests/Regression: a Renderer with its settings and no window or graph

#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Scheduling/TbbTaskService.h"
#include "Scene/ECS/RendererECSManager.h"
#include "Scene/Objects/ObjectManager.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Assets/MaterialDescription.h>
#include <BasicRenderer/Pipeline/MeshDrawWorkload.h>
#include <BasicRenderer/StaticImport/Advanced/StaticImportPreparation.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadPolicyService.h>
#include <Render/Runtime/UploadPolicyServiceAccess.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace static_shadow_reports {

constexpr std::uint32_t kTemplate = 3u;
constexpr float kScale = 3.0f, kMeshRadius = 2.0f, kDisplacement = 0.5f;
constexpr std::array kX = { 100.0f, 500.0f };

struct Report {
	std::vector<DirectX::XMFLOAT4> spheres;
	std::uint64_t drawSetSequence;
	bool arrived;
};

// Two placements of a mesh whose sphere is off its origin. casts: with the shadow pass among its workloads.
std::vector<br::render::StaticGroupBuildInfo> Placements(bool casts) {
	MaterialDescription description;
	description.name = "stone";
	const auto material = Material::CreateShared(description);
	org::clod::ClusterLODPrebuiltData data;
	data.objectBoundingSphere.sphere = { 1.0f, 0.0f, 0.0f, kMeshRadius };
	const auto mesh = Mesh::CreateShared(std::make_unique<std::vector<std::byte>>(), 12u, std::nullopt, 0u, std::vector<UINT32>{},
		std::vector<MeshUvSetData>{}, material, 0u, std::move(data));
	br::import::RenderableAssetPart part;
	part.name = "stone";
	part.meshes.push_back(mesh);
	const std::vector parts = { part };
	std::vector<DirectX::XMMATRIX> objects;
	for (const float x : kX) objects.push_back(DirectX::XMMatrixScaling(kScale, kScale, kScale) * DirectX::XMMatrixTranslation(x, 0.0f, 0.0f));
	auto classified = br::staticimport::ClassifyDirectStaticGroupFromReadyParts(0x1234567890ull, 1u, objects, parts);
	std::vector<br::render::StaticGroupBuildInfo> groups;
	for (auto& group : classified) {
		// What the geometry registration fills in (StaticImportStreamingPump.cpp).
		for (auto& meshTemplate : group.buildInfo.meshTemplates) {
			meshTemplate.meshTemplateIndex = kTemplate;
			meshTemplate.skinnedAssemblyBounds.sphere = { 1.0f, 0.0f, 0.0f, kMeshRadius };
			ForEachMeshDrawWorkload(*mesh, *material, [&](const DrawWorkloadKey& key) {
				if (casts || key.renderPhase != RenderPhase(Engine::Primary::ShadowMapsPass)) meshTemplate.workloadKeys.push_back(key);
			});
		}
		groups.push_back(std::move(group.buildInfo));
	}
	return groups;
}

bool Matches(const Report& report) {
	return report.spheres.size() == kX.size() && std::ranges::all_of(kX, [&](float x) {
		return std::ranges::any_of(report.spheres, [&](const DirectX::XMFLOAT4& sphere) {
			return std::abs(sphere.x - (x + kScale)) < 1e-2f && std::abs(sphere.y) < 1e-2f && std::abs(sphere.z) < 1e-2f &&
				std::abs(sphere.w - (kMeshRadius + kDisplacement) * kScale) < 1e-2f;
		});
	});
}

// Publishes the placements and hides, shows and removes them: what each step reported.
std::vector<std::vector<Report>> Steps(bool casts, bool& sequencesHold) {
	const auto manager = ObjectManager::CreateUnique();
	std::vector<Report> reports;
	manager->SetStaticShadowChangeCallback(
		[&](std::vector<DirectX::XMFLOAT4> spheres, std::uint64_t drawSetSequence, bool arrived) {
			reports.push_back({ std::move(spheres), drawSetSequence, arrived });
		},
		[](std::uint32_t meshTemplate) { return meshTemplate == kTemplate ? kDisplacement : 1000.0f; });

	std::vector<std::vector<Report>> steps;
	const auto step = [&](auto&& change) {
		const std::uint64_t before = manager->DrawSetWriteSequence();
		change();
		for (const Report& report : reports) sequencesHold &= report.drawSetSequence > before && report.drawSetSequence <= manager->DrawSetWriteSequence();
		steps.push_back(std::exchange(reports, {}));
	};
	br::render::StaticObjectResidencyHandle handle;
	step([&] {
		br::render::StaticImportReservation reservation;
		reservation.id = 1u;
		reservation.build = ObjectManager::PrepareStaticImportBuildBatch(Placements(casts));
		auto published = manager->PublishStaticImportTransaction(manager->MaterializeStaticImportTransaction(std::move(reservation)));
		if (!published.removalPayloads.empty()) handle.destructionPayload = std::move(published.removalPayloads.front());
	});
	std::array handles = { &handle };
	step([&] { (void)manager->SetStaticObjectsVisibleBulk(handles, false); });
	step([&] { (void)manager->SetStaticObjectsVisibleBulk(handles, true); });
	const std::vector payloads = { handle.destructionPayload };
	step([&] { (void)manager->RemoveStaticObjectsBulk(payloads); });
	manager->SetStaticShadowChangeCallback({});
	return steps;
}

int Run() {
	bool sequencesHold = true;
	const auto none = Steps(false, sequencesHold);
	if (!seq::Control(std::ranges::all_of(none, [](const auto& reports) { return reports.empty(); }), "placements without a shadow pass report nothing"))
		return seq::kBroken;

	const auto steps = Steps(true, sequencesHold);
	constexpr std::array<const char*, 4> names = { "published", "hidden", "shown", "removed" };
	constexpr std::array arrives = { true, false, true, false };
	int result = seq::kPass;
	for (std::size_t i = 0; i < names.size(); ++i) {
		if (steps[i].size() == 1u && steps[i][0].arrived == arrives[i] && Matches(steps[i][0])) continue;
		std::printf("BUG: expected placements that were %s to be reported once as %s, with a sphere each of radius %.2f; got %zu reports\n", names[i],
			arrives[i] ? "arrived" : "left", (kMeshRadius + kDisplacement) * kScale, steps[i].size());
		for (const Report& report : steps[i]) {
			for (const auto& sphere : report.spheres)
				std::printf("  %s: (%.3f, %.3f, %.3f) radius %.3f\n", report.arrived ? "arrived" : "left", sphere.x, sphere.y, sphere.z, sphere.w);
		}
		result = seq::kBug;
	}
	if (!sequencesHold) {
		std::puts("BUG: expected each report to name a draw set version made by its own change");
		result = seq::kBug;
	}
	return result;
}

int Test() {
	_putenv_s("BASICRENDERER_VULKAN_VALIDATION", "0");
	_putenv_s("BASICRENDERER_RHI_BACKEND", "d3d12");
	(void)seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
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
	runtime->Uploads()->Initialize();
	runtime->Uploads()->SetOwnerThread();
	const auto uploadPolicies = org::runtime::CreateDefaultUploadPolicyService(runtime->Uploads());
	uploadPolicies->Initialize();
	org::runtime::SetActiveUploadPolicyService(uploadPolicies.get());
	br::TaskSchedulerManager::GetInstance().Initialize();
	const int result = Run();
	std::fflush(stdout);
	return result;
}

} // namespace static_shadow_reports

int main() {
	return seq::Finish(&static_shadow_reports::Test); // Ends the process without the static destructors: the renderer never started.
}
