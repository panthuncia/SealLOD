// The wind's phase of one placed object whose asset has several parts (a tree's trunk and foliage). ProceduralWind.hlsl takes the phase
// of a placement from SkinnedAssemblyPlacementGPU::phaseSeed, so all parts of one object must have the same one (ObjectManager.cpp,
// SkinnedPlacementPhaseSeed): that rule is the expected value here. stableSceneID, by which the wind finds last frame's state, is each part's own.
//
// The path is the static import's: ClassifyDirectStaticGroupFromReadyParts makes a group per part, then ObjectManager builds the placements.
// Of the packet path only the packet is looked at: it must name the groups its placements are made from.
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
#include <BasicRenderer/StaticImport/Advanced/StaticImportPreparation.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadPolicyService.h>
#include <Render/Runtime/UploadPolicyServiceAccess.h>

#include <cstdio>
#include <memory>
#include <optional>
#include <vector>

namespace screen_wind_phase {

constexpr std::uint32_t kTrunkType = 7, kFoliageType = 9, kSecondTrunkType = 11, kSecondTrunkTransform = 42; // skinning type slots; any two that differ

br::import::RenderableAssetPart Part(const char* name) {
	MaterialDescription description;
	description.name = name;
	org::clod::ClusterLODPrebuiltData data;
	data.objectBoundingSphere.sphere = { 0.0f, 0.0f, 0.0f, 1.0f };
	br::import::RenderableAssetPart part;
	part.name = name;
	part.meshes.push_back(Mesh::CreateShared(std::make_unique<std::vector<std::byte>>(), 12u, std::nullopt, 0u, std::vector<UINT32>{},
		std::vector<MeshUvSetData>{}, Material::CreateShared(description), 0u, std::move(data)));
	return part;
}

int Run() {
	const std::vector<br::import::RenderableAssetPart> parts = { Part("trunk"), Part("foliage") };
	const std::vector<DirectX::XMMATRIX> objects = { DirectX::XMMatrixIdentity(), DirectX::XMMatrixTranslation(500.0f, 0.0f, 0.0f) };
	auto classified = br::staticimport::ClassifyDirectStaticGroupFromReadyParts(0x1234567890ull, 1u, objects, parts);
	if (!seq::Control(classified.size() == 2u, "the asset gives a static group per part")) return seq::kBroken;

	std::vector<br::render::StaticGroupBuildInfo> groups;
	for (std::size_t i = 0; i < classified.size(); ++i) {
		// What the geometry registration fills in for a mesh with wind (StaticImportStreamingPump.cpp).
		for (auto& mesh : classified[i].buildInfo.meshTemplates) {
			std::vector<br::render::SkinnedAssemblySlot> slots{ { .typeSlot = i == 0u ? kTrunkType : kFoliageType } };
			// The trunk's asset has a second skeleton, which is placed in the asset.
			if (i == 0u) slots.push_back({ .typeSlot = kSecondTrunkType, .transformIndex = kSecondTrunkTransform, .bounds = { { 5.0f, 0.0f, 0.0f, 2.0f } } });
			mesh.skinnedAssemblySlots = std::make_shared<const std::vector<br::render::SkinnedAssemblySlot>>(std::move(slots));
			mesh.skinnedAssemblyBounds.sphere = { 0.0f, 0.0f, 0.0f, 1.0f };
			mesh.skinnedBoundsScale = 1.0f;
		}
		groups.push_back(std::move(classified[i].buildInfo));
	}

	int result = seq::kPass;
	const auto packet = ObjectManager::BuildStaticImportPacket(ObjectManager::PrepareStaticImportPacketPlan(groups));
	if (!seq::Control(packet.transformRanges.size() == 2u, "the packet has a transform range per part")) return seq::kBroken;
	const auto &trunk = packet.transformRanges[0], &foliage = packet.transformRanges[1];
	if (trunk.sourceGroupID == 0u || trunk.sourceGroupID != foliage.sourceGroupID || trunk.stableGroupID == foliage.stableGroupID) {
		std::printf("BUG screen-1: expected the packet's parts to share one source group and have an ID each, got sources 0x%llx 0x%llx, IDs 0x%llx 0x%llx\n",
			static_cast<unsigned long long>(trunk.sourceGroupID), static_cast<unsigned long long>(foliage.sourceGroupID),
			static_cast<unsigned long long>(trunk.stableGroupID), static_cast<unsigned long long>(foliage.stableGroupID));
		result = seq::kBug;
	}

	const auto manager = ObjectManager::CreateUnique();
	br::render::StaticImportReservation reservation;
	reservation.id = 1u;
	reservation.build = ObjectManager::PrepareStaticImportBuildBatch(groups);
	const auto transaction = manager->MaterializeStaticImportTransaction(std::move(reservation));

	// [part][object]
	std::uint32_t ids[2][2]{}, phases[2][2]{};
	std::uint32_t seen[2]{}, seconds = 0;
	for (std::size_t i = 0; i < transaction.skinnedAssemblyPlacements.size(); ++i) {
		const auto& pending = transaction.skinnedAssemblyPlacements[i];
		if (pending.placement.skinningTypeSlot == kSecondTrunkType) {
			// It follows the object's first record, moves by itself, and draws nothing of its own.
			const auto& first = transaction.skinnedAssemblyPlacements[i - 1u];
			const auto &a = first.placement, &b = pending.placement;
			if (a.skinningTypeSlot != kTrunkType || a.slotCount != 2u || b.slotCount != 0u || a.instanceTransformIndex != b.instanceTransformIndex ||
				a.stableSceneID == b.stableSceneID || a.phaseSeed == b.phaseSeed || a.slotTransformIndex != UINT32_MAX || b.slotTransformIndex != kSecondTrunkTransform ||
				b.localBoundingSphere.x != 5.0f || first.drawRecordRowIndices.empty() || !pending.drawRecordRowIndices.empty()) {
				std::printf("BUG: the record of an object's second skeleton is wrong\n");
				result = seq::kBug;
			}
			++seconds;
			continue;
		}
		const std::size_t part = pending.placement.skinningTypeSlot == kTrunkType ? 0u : 1u;
		if (seen[part] < 2u) { // in the order of the transforms
			ids[part][seen[part]] = pending.placement.stableSceneID;
			phases[part][seen[part]] = pending.placement.phaseSeed;
		}
		++seen[part];
	}
	if (!seq::Control(seen[0] == 2u && seen[1] == 2u && seconds == 2u, "each skeleton of a part has a placement per object")) return seq::kBroken;
	if (!seq::Control(ids[0][0] != ids[0][1] && ids[1][0] != ids[1][1], "two objects have identities of their own")) return seq::kBroken;
	if (!seq::Control(phases[0][0] != phases[0][1], "two objects have phases of their own")) return seq::kBroken;

	for (std::size_t object = 0; object < 2u; ++object) {
		if (ids[0][object] == ids[1][object]) {
			std::printf("BUG screen-1: expected the parts of object %zu to have an identity each, got 0x%08x for both\n", object, ids[0][object]);
			result = seq::kBug;
		}
		if (phases[0][object] == phases[1][object]) continue;
		std::printf("BUG screen-1: expected the foliage of object %zu to have the trunk's phase 0x%08x, got 0x%08x\n", object,
			phases[0][object], phases[1][object]);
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

} // namespace screen_wind_phase

int main() {
	return seq::Finish(&screen_wind_phase::Test); // Ends the process without the static destructors: the renderer never started.
}
