// Procedural wind moves the skinned placements ObjectManager publishes (Builtin::ActiveSkinnedAssemblyPlacements). Objects a scene adds, as
// any USD or glTF import does, must be in that list as statically imported ones are:
//   an object whose mesh has wind bones gets one placement for each transform, however many of its meshes share the skeleton; its
//   sphere holds all of these meshes, and two objects sway in phases of their own;
//   a mesh without a skeleton, or with one that has no wind bones, gets none;
//   an object with several skeletons, one of which the wind moves, has one placement for each, in their order; the one of a skeleton
//   that plays a clip names the row that the CPU poses;
//   removing the object takes its placements out.
// The CPU makes the palette of a wind skeleton once, not in every frame, and rests it even when it has a clip.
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
#include <BasicRenderer/Scene/Animation/Animation.h>
#include <BasicRenderer/Scene/Animation/AnimationClip.h>
#include <BasicRenderer/Runtime/Detail/PoseInstanceRegistrationService.h>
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

// A clip that holds the root 10 along x.
std::shared_ptr<Skeleton> WithClip(const std::shared_ptr<Skeleton>& skeleton) {
	auto clip = std::make_shared<AnimationClip>();
	clip->addPositionKeyframe(0.0f, DirectX::XMFLOAT3(10.0f, 0.0f, 0.0f));
	clip->addPositionKeyframe(1.0f, DirectX::XMFLOAT3(10.0f, 0.0f, 0.0f));
	auto animation = std::make_shared<Animation>("walk");
	animation->nodesMap["root"] = clip;
	skeleton->AddAnimation(animation);
	return skeleton;
}

br::render::PoseInstanceRegistrationService poses; // gives instances their rows in the skeleton manager

std::shared_ptr<MeshInstance> MakeInstance(const std::vector<std::shared_ptr<Skeleton>>& skeletons, float x) {
	org::clod::ClusterLODPrebuiltData data;
	data.objectBoundingSphere.sphere = { x, 0.0f, 0.0f, 1.0f };
	auto mesh = Mesh::CreateShared(std::make_unique<std::vector<std::byte>>(), 12u, std::nullopt, 0u, std::vector<UINT32>{},
		std::vector<MeshUvSetData>{}, Material::CreateShared(MaterialDescription{}), 0u, std::move(data));
	std::vector<MeshSkeletonSlot> slots;
	for (const auto& skeleton : skeletons) slots.push_back({ .skeleton = skeleton });
	if (!slots.empty()) mesh->SetSkeletonSlots(std::move(slots));
	auto instance = MeshInstance::CreateShared(mesh);
	instance->SetPoseRegistrationService(&poses);
	instance->AcquirePose();
	instance->SyncSkinningStateFromSkeleton();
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
	poses.Configure(skeletons.get(), {});
	const auto active = [&] {
		const auto buffer = std::dynamic_pointer_cast<SortedUnsignedIntBuffer>(objects->ProvideResource(Builtin::ActiveSkinnedAssemblyPlacements));
		return buffer ? buffer->LiveSize() : ~std::size_t{ 0 };
	};
	if (!seq::Control(active() == 0u, "no placement is active in an empty scene")) return seq::kBroken;

	const auto wind = MakeSkeleton(true), posed = MakeSkeleton(false);
	Components::MeshInstances tree, other;
	tree.meshInstances = { MakeInstance({ wind }, 0.0f), MakeInstance({ wind }, 10.0f), MakeInstance({}, 0.0f) };
	other.meshInstances = { MakeInstance({ posed }, 0.0f), MakeInstance({}, 0.0f) };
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

	// A mesh of a tree and a rig with a clip.
	Components::MeshInstances mixed;
	mixed.meshInstances = { MakeInstance({ MakeSkeleton(true), WithClip(MakeSkeleton(false)) }, 0.0f) };
	const auto& mixedSkeletons = mixed.meshInstances[0]->GetSkins();
	for (const auto& skeleton : mixedSkeletons) if (skeleton->GetAnimationCount() != 0u) skeleton->SetAnimation(0);
	PerObjectCB fourth{};
	fourth.modelMatrix = DirectX::XMMatrixIdentity();
	fourth.stableSceneIdLo = 14u;
	const auto mixedInfo = objects->AddObjectsBulk({ { fourth, &mixed, nullptr } });
	const auto& mixedRows = mixedInfo[0].skinnedAssemblyPlacementIndices;
	Expect(mixedRows.size() == 2u && mixedRows[1] == mixedRows[0] + 1u, "neighbouring placements for a tree and a rig");
	if (mixedRows.size() == 2u) {
		const auto& treePlacement = objects->GetSkinnedPlacement(mixedRows[0]);
		const auto& rigPlacement = objects->GetSkinnedPlacement(mixedRows[1]);
		Expect(treePlacement.slotCount == 2u && rigPlacement.slotCount == 0u, "the number of skeletons in the first one");
		Expect(rigPlacement.skinningTypeSlot == treePlacement.skinningTypeSlot + 1u, "the rig's own row in its placement");
	}
	const auto tangled = MakeInstance({ WithClip(MakeSkeleton(true)) }, 0.0f);
	const auto torn = tangled->GetSkin();
	torn->SetAnimation(0);
	torn->UpdateTransforms(0.5f);
	mixedSkeletons[1]->UpdateTransforms(0.5f);
	const auto rootX = [](Skeleton& skeleton) { return DirectX::XMVectorGetX(skeleton.GetBoneMatrices()[0].r[3]); };
	if (!seq::Control(std::abs(rootX(*mixedSkeletons[1]) - 10.0f) < 0.01f, "the rig's clip moves its root")) return seq::kBroken;
	Expect(std::abs(rootX(*torn)) < 0.01f, "a wind skeleton with a clip at rest on the CPU");

	// The CPU's palettes: the wind's skeleton is made once, the other in every frame.
	const auto swaying = tree.meshInstances[0]->GetSkin(), animated = other.meshInstances[0]->GetSkin();
	skeletons->BeginFrame(1u);
	skeletons->TickAnimations(0.016f);
	skeletons->UpdateAllDirtyInstances();
	if (!seq::Control(!swaying->IsPoseDirty() && !animated->IsPoseDirty(), "every palette is uploaded once")) return seq::kBroken;
	skeletons->BeginFrame(2u);
	skeletons->TickAnimations(0.016f);
	Expect(!mixedSkeletons[0]->IsPoseDirty() && !torn->IsPoseDirty(), "no work for a tree beside a rig, nor for one with a clip");
	if (!seq::Control(mixedSkeletons[1]->IsPoseDirty(), "the rig beside the tree is posed in every frame")) return seq::kBroken;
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
