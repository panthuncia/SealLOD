// Procedural wind moves the skinned placements ObjectManager publishes (Builtin::ActiveSkinnedAssemblyPlacements). Objects a scene adds, as
// any USD or glTF import does, must be in that list as statically imported ones are:
//   an object whose mesh has wind bones gets one placement for each transform, however many of its meshes share the skeleton; its
//   sphere holds all of these meshes, and two objects sway in phases of their own;
//   a mesh without a skeleton, or with one that has no wind bones, gets none;
//   removing the object takes its placements out.
// The CPU makes the palette of such a skeleton once, not in every frame.
// Creates a D3D12 device, because the managers own buffers; dispatches and draws nothing.
// Returns 0 pass, 1 bug, 2 broken control or setup, 77 without a D3D12 device.
#include "pch.h"

#include "seq_renderer_settings.h" // tests/Regression: a Renderer with its settings and no window or graph

#include "Animation/Skeletons/SkeletonManager.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Scheduling/TbbTaskService.h"
#include "Scene/ECS/RendererECSManager.h"
#include "Scene/Objects/ObjectManager.h"
#include "../../generated/BuiltinResources.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Assets/Geometry/MeshInstance.h>
#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Assets/MaterialDescription.h>
#include <BasicRenderer/Extensions/Buffers/BufferView.h>
#include <BasicRenderer/Extensions/Buffers/SortedUnsignedIntBuffer.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadPolicyService.h>
#include <Render/Runtime/UploadPolicyServiceAccess.h>

#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <vector>

namespace motion_wind_placements {

std::shared_ptr<Skeleton> MakeSkeleton(bool wind) {
	return std::make_shared<Skeleton>(std::vector<std::string>{ "root" }, std::vector<std::int32_t>{ -1 },
		std::vector<Skeleton::Matrix>{ DirectX::XMMatrixIdentity() }, std::vector<Components::Transform>{}, std::vector<Skeleton::Matrix>{},
		wind ? std::vector<std::uint32_t>{ 0u } : std::vector<std::uint32_t>{});
}

std::shared_ptr<MeshInstance> MakeInstance(SkeletonManager& skeletons, const std::shared_ptr<Skeleton>& skeleton, float x) {
	org::clod::ClusterLODPrebuiltData data;
	data.objectBoundingSphere.sphere = { x, 0.0f, 0.0f, 1.0f };
	auto mesh = Mesh::CreateShared(std::make_unique<std::vector<std::byte>>(), 12u, std::nullopt, 0u, std::vector<UINT32>{},
		std::vector<MeshUvSetData>{}, Material::CreateShared(MaterialDescription{}), 0u, std::move(data));
	if (skeleton) mesh->SetBaseSkin(skeleton);
	auto instance = MeshInstance::CreateShared(mesh);
	if (skeleton) {
		skeletons.AcquireSkinningInstance(instance->GetSkin());
		instance->SyncSkinningStateFromSkeleton();
	}
	instance->SetBufferViewUsingBaseMesh(org::BufferView::CreateUnique(std::weak_ptr<org::ViewedDynamicBufferBase>{}, 0u,
		sizeof(PerMeshInstanceCB), sizeof(PerMeshInstanceCB)));
	return instance;
}

int bugs = 0;
void Expect(bool holds, const char* what) {
	if (holds) return;
	std::printf("BUG wind placements: expected %s\n", what);
	++bugs;
}

int Run(const std::shared_ptr<org::runtime::IUploadService>& uploads) {
	const auto objects = ObjectManager::CreateUnique();
	const auto skeletons = SkeletonManager::CreateUnique();
	skeletons->SetUploadService(uploads);
	const auto active = [&] {
		const auto buffer = std::dynamic_pointer_cast<SortedUnsignedIntBuffer>(objects->ProvideResource(Builtin::ActiveSkinnedAssemblyPlacements));
		return buffer ? buffer->LiveSize() : ~std::size_t{ 0 };
	};
	if (!seq::Control(active() == 0u, "no placement is active in an empty scene")) return seq::kBroken;

	const auto wind = MakeSkeleton(true), posed = MakeSkeleton(false);
	Components::MeshInstances tree, other;
	tree.meshInstances = { MakeInstance(*skeletons, wind, 0.0f), MakeInstance(*skeletons, wind, 10.0f), MakeInstance(*skeletons, nullptr, 0.0f) };
	other.meshInstances = { MakeInstance(*skeletons, posed, 0.0f), MakeInstance(*skeletons, nullptr, 0.0f) };
	Components::InstanceTransforms two;
	two.transforms = { DirectX::XMMatrixIdentity(), DirectX::XMMatrixTranslation(100.0f, 0.0f, 0.0f) };

	PerObjectCB first{}, second{}, third{};
	first.modelMatrix = second.modelMatrix = third.modelMatrix = DirectX::XMMatrixIdentity();
	first.stableSceneIdLo = 11u;
	second.stableSceneIdLo = 12u;
	third.stableSceneIdLo = 13u;
	const auto infos = objects->AddObjectsBulk({ { first, &tree, nullptr }, { second, &tree, &two }, { third, &other, nullptr } });
	if (!seq::Control(infos.size() == 3u && infos[1].instanceDrawRecordIndices.size() == 6u && infos[2].instanceDrawRecordIndices.size() == 2u,
		"every mesh of every transform has a draw record")) return seq::kBroken;

	Expect(infos[0].skinnedAssemblyPlacementIndices.size() == 1u, "one placement of an object whose two meshes share a wind skeleton");
	Expect(infos[1].skinnedAssemblyPlacementIndices.size() == 2u, "one placement for each transform");
	Expect(infos[2].skinnedAssemblyPlacementIndices.empty(), "no placement without wind bones");
	Expect(active() == 3u, "all of them active");
	if (bugs != 0) return seq::kBug;

	const auto placement = [&](const Components::ObjectDrawInfo& info, std::size_t i) {
		return objects->GetSkinnedPlacement(info.skinnedAssemblyPlacementIndices[i]);
	};
	const auto sphere = placement(infos[0], 0).localBoundingSphere;
	Expect(std::abs(sphere.x - 5.0f) < 0.01f && std::abs(sphere.w - 6.0f) < 0.01f, "a sphere that holds both meshes (centre 5, radius 6)");
	Expect(placement(infos[0], 0).skinningTypeSlot == tree.meshInstances[0]->GetPerMeshInstanceBufferData().skinningInstanceSlot,
		"the skinning slot of the skeleton");
	Expect(placement(infos[0], 0).phaseSeed != placement(infos[1], 0).phaseSeed && placement(infos[1], 0).phaseSeed != placement(infos[1], 1).phaseSeed,
		"a phase for each tree");
	Expect(placement(infos[1], 0).instanceTransformIndex != placement(infos[1], 1).instanceTransformIndex, "a transform for each placement");

	objects->RemoveObject(&infos[1]);
	Expect(active() == 1u, "one placement left when an object with two is gone");

	// The CPU's palettes: the wind's skeleton is made once, the other in every frame.
	const auto swaying = tree.meshInstances[0]->GetSkin(), animated = other.meshInstances[0]->GetSkin();
	skeletons->BeginFrame(1u);
	skeletons->TickAnimations(0.016f);
	skeletons->UpdateAllDirtyInstances();
	if (!seq::Control(!swaying->IsPoseDirty() && !animated->IsPoseDirty(), "every palette is uploaded once")) return seq::kBroken;
	skeletons->BeginFrame(2u);
	skeletons->TickAnimations(0.016f);
	Expect(!swaying->IsPoseDirty(), "no work in a frame for a skeleton that the wind moves");
	if (!seq::Control(animated->IsPoseDirty(), "a skeleton without wind bones is posed in every frame")) return seq::kBroken;
	return bugs == 0 ? seq::kPass : seq::kBug;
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
	return seq::Finish([&] { return Run(runtime->Uploads()); }); // ends the process with the runtime alive
}

} // namespace motion_wind_placements

int main() {
	return seq::Finish(&motion_wind_placements::Test); // Ends the process without the static destructors: the renderer never started.
}
