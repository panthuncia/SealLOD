// The bounds a skinned mesh instance is culled with must hold the animated mesh, also after the instance got its row in the mesh
// template buffer.
//
// MeshInstance::SyncSkinningStateFromSkeleton puts Mesh::GetAnimatedBoundingSphere of the playing animation into the row that CLod's
// object culling reads (ClodHostLoadCoarseCullBounds). MeshManager::AddMeshInstance then gives the instance its row through
// SetBufferViewUsingBaseMesh, which must not go back to the rest pose's sphere. The mesh is a sphere of radius 2 around x = 1; its one
// bone moves it by 10 along x for the whole animation, so every animated position lies within 2 of x = 11 and none is in the rest sphere.
// The renderer draws a frozen copy of the scene's instance, so that is checked as well. CPU only: no mesh manager is set.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "BasicRenderer/Extensions/Buffers/BufferView.h"
#include "BasicRenderer/Scene/Animation/Animation.h"
#include "BasicRenderer/Scene/Animation/AnimationClip.h"
#include "BasicRenderer/Scene/Animation/Skeleton.h"

namespace {

constexpr float kRestX = 1.0f, kRadius = 2.0f, kMove = 10.0f;

std::shared_ptr<Mesh> AnimatedMesh() {
	org::clod::ClusterLODPrebuiltData data;
	data.objectBoundingSphere.sphere = { kRestX, 0.0f, 0.0f, kRadius };
	auto mesh = Mesh::CreateShared(std::make_unique<std::vector<std::byte>>(), 12u, std::nullopt, 0u, std::vector<UINT32>{}, std::vector<MeshUvSetData>{},
		nullptr, 0u, std::move(data));
	auto skeleton = std::make_shared<Skeleton>(std::vector<std::string>{ "root" }, std::vector<std::int32_t>{ -1 },
		std::vector<Skeleton::Matrix>{ DirectX::XMMatrixIdentity() });
	auto clip = std::make_shared<AnimationClip>();
	clip->addPositionKeyframe(0.0f, DirectX::XMFLOAT3(kMove, 0.0f, 0.0f));
	clip->addPositionKeyframe(1.0f, DirectX::XMFLOAT3(kMove, 0.0f, 0.0f));
	auto animation = std::make_shared<Animation>("walk");
	animation->nodesMap["root"] = clip;
	skeleton->AddAnimation(animation);
	mesh->SetBaseSkin(skeleton);
	return mesh;
}

// Whether the row's sphere, grown as the culling grows it, holds the animated mesh.
bool HoldsAnimatedMesh(const MeshInstance& instance) {
	const auto& row = instance.GetPerMeshInstanceBufferData();
	const auto& sphere = row.boundingSphere.sphere;
	const float distance = std::hypot(sphere.x - (kRestX + kMove), sphere.y, sphere.z);
	return distance + kRadius <= sphere.w * (std::max)(row.deformedBoundsScale, 1.0f) + 1e-2f;
}

std::unique_ptr<org::BufferView> Row() {
	return org::BufferView::CreateUnique(std::weak_ptr<org::ViewedDynamicBufferBase>{}, 0u, sizeof(PerMeshInstanceCB), sizeof(PerMeshInstanceCB));
}

int Run() {
	const auto mesh = AnimatedMesh();
	auto instance = MeshInstance::CreateShared(mesh);
	if (!instance->GetSkin() || HoldsAnimatedMesh(*instance)) {
		std::puts("CONTROL broken: without an animation the instance should have a skeleton and the rest sphere");
		return 2;
	}
	instance->GetSkin()->SetAnimation(0);
	instance->SyncSkinningStateFromSkeleton();
	auto copy = MeshInstance::CreateFrozenCopy(*instance);
	if (!HoldsAnimatedMesh(*instance) || !HoldsAnimatedMesh(*copy)) {
		std::puts("CONTROL broken: with an animation the instance and its copy should have the animated sphere");
		return 2;
	}
	std::puts("CONTROL ok: the playing animation's sphere holds the animated mesh before the instance is registered");

	int bugs = 0;
	const auto check = [&](MeshInstance& target, const char* name) {
		target.SetBufferViewUsingBaseMesh(Row());
		if (HoldsAnimatedMesh(target)) return;
		const auto& sphere = target.GetPerMeshInstanceBufferData().boundingSphere.sphere;
		std::printf("BUG animated_bounds_survive_registration (%s): expected a sphere holding x = %g +- %g, got centre x = %g, radius %g\n", name,
			kRestX + kMove, kRadius, sphere.x, sphere.w);
		++bugs;
	};
	check(*instance, "the scene's instance");
	check(*copy, "the renderer's copy");
	if (bugs == 0) std::puts("PASS: the animated sphere stays");
	return bugs == 0 ? 0 : 1;
}

} // namespace

int main() {
	try {
		return Run();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "setup failed: %s\n", e.what());
		return 2;
	}
}
