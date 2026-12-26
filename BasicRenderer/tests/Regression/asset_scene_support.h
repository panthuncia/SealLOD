// Shared by the asset_ tests that place an imported model in a scene: where the renderer is told to draw each instance. CPU only.
#pragma once

#include "rev_test_support.h"

#include "Assets/Import/GlTF/GlTFLoader.h"

#include <BasicRenderer/Assets/ShaderArtifactCompilation.h>
#include <BasicRenderer/Scene/Components.h>
#include <BasicRenderer/Scene/Scene.h>
#include <BasicRenderer/Scene/SceneRenderBridge.h>

#include <DirectXMath.h>

#include <optional>
#include <string>
#include <vector>

namespace asset {

inline void AddActive(flecs::entity entity)
{
	entity.add<Components::Active>();
	entity.children([](flecs::entity child) { AddActive(child); });
}

// Loads a glTF, instantiates it at world as scripts do, runs the transform systems and exports the frame snapshot. The renderer draws
// a renderable once per instance transform, taken as it is, or without them once at its matrix. movedTo: the root's position is set to
// it after a first frame, as a script moves a model.
inline std::optional<std::vector<DirectX::XMMATRIX>> DrawnMatrices(const std::filesystem::path& file, DirectX::XMMATRIX world,
	std::optional<DirectX::XMFLOAT3> movedTo = std::nullopt)
{
	const auto payload = GlTFLoader::LoadImportedAssetFromFile(file.string());
	if (!payload || payload->parts.size() != 1u) return std::nullopt;

	br::assets::RegisterHeadlessStaticImportSettings(); // the settings a scene reads as it is made
	Scene scene;
	const flecs::entity root = scene.InstantiateModel(*payload, L"model", world);
	// An active scene tags its entities; activating this one would need the renderer's services.
	AddActive(root);
	scene.PropagateTransforms();
	if (movedTo) {
		root.set<Components::Position>({ DirectX::XMLoadFloat3(&*movedTo) });
		root.add<Components::TransformDirty>();
		scene.PropagateTransforms();
	}

	const br::render::SceneRenderBridge bridge;
	const auto snapshot = bridge.ExportSnapshot(scene, 1, 1);
	std::vector<DirectX::XMMATRIX> drawn;
	for (const auto& renderable : snapshot.changedRenderables) {
		if (renderable.hasInstanceTransforms && !renderable.instanceTransforms.transforms.empty()) {
			for (const auto& transform : renderable.instanceTransforms.transforms) drawn.push_back(transform.matrix);
		} else {
			drawn.push_back(renderable.matrix.matrix);
		}
	}
	return drawn;
}

inline DirectX::XMFLOAT3 Transform(DirectX::XMFLOAT3 point, DirectX::XMMATRIX matrix)
{
	DirectX::XMFLOAT3 result{};
	DirectX::XMStoreFloat3(&result, DirectX::XMVector3Transform(DirectX::XMLoadFloat3(&point), matrix));
	return result;
}

inline bool Near(const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b, float tolerance = 1.0e-3f)
{
	return std::fabs(a.x - b.x) <= tolerance && std::fabs(a.y - b.y) <= tolerance && std::fabs(a.z - b.z) <= tolerance;
}
}
