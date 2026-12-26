// A skinned glTF mesh is placed by its joints alone (glTF 2.0, 3.7.3.3): the transform of the node that holds the mesh is not applied as
// well. Exporters put mesh and joints under one node that turns or scales the whole model, and the joints already include it.

#include "rev_test_support.h"

#include "Assets/Import/GlTF/GlTFLoader.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>

#include <nlohmann/json.hpp>

#include <DirectXMath.h>

#include <optional>

namespace {
using namespace DirectX;
using nlohmann::json;
namespace fs = std::filesystem;

// The grid's buffer, then a joint index quadruple and four weights per vertex: everything on joint 0.
void WriteSkinnedBuffer(const fs::path& path)
{
	rev::WriteGridBuffer(path, false);
	std::ofstream out(path, std::ios::binary | std::ios::app);
	const std::uint8_t joints[4] = {};
	const float weights[4] = { 1, 0, 0, 0 };
	for (int i = 0; i < 25; ++i) out.write(reinterpret_cast<const char*>(joints), sizeof(joints));
	for (int i = 0; i < 25; ++i) out.write(reinterpret_cast<const char*>(weights), sizeof(weights));
}

// A root node with the given transform, over the skinned mesh and its joint, both untransformed.
void WriteSkinnedGltf(const fs::path& path, json root)
{
	json file = json::parse(rev::GridGltfJson("skinned.bin", "[1,1,1,1]"));
	const int joints = file["buffers"][0]["byteLength"].get<int>(), weights = joints + 25 * 4;
	file["buffers"][0]["byteLength"] = weights + 25 * 16;
	file["bufferViews"].push_back({ { "buffer", 0 }, { "byteOffset", joints }, { "byteLength", 25 * 4 } });
	file["bufferViews"].push_back({ { "buffer", 0 }, { "byteOffset", weights }, { "byteLength", 25 * 16 } });
	file["accessors"].push_back({ { "bufferView", 3 }, { "componentType", 5121 }, { "count", 25 }, { "type", "VEC4" } });
	file["accessors"].push_back({ { "bufferView", 4 }, { "componentType", 5126 }, { "count", 25 }, { "type", "VEC4" } });
	file["meshes"][0]["primitives"][0]["attributes"]["JOINTS_0"] = 3;
	file["meshes"][0]["primitives"][0]["attributes"]["WEIGHTS_0"] = 4;
	file["skins"] = json::array({ { { "joints", json::array({ 2 }) } } }); // no inverse bind matrices: identity
	root["children"] = json::array({ 1, 2 });
	file["nodes"] = json::array({ std::move(root), { { "mesh", 0 }, { "skin", 0 } }, { { "name", "joint" } } });
	std::ofstream(path) << file.dump();
}

// Where the renderer draws the mesh's point (1, 0, 0) in the rest pose: inverse bind matrix, bone, then the part's placement.
std::optional<float> DrawnX(const fs::path& file)
{
	const auto payload = GlTFLoader::LoadImportedAssetFromFile(file.string());
	if (!payload || payload->parts.size() != 1u || payload->parts[0].meshes.size() != 1u) return std::nullopt;
	const auto& part = payload->parts[0];
	const auto base = part.meshes[0]->GetBaseSkin();
	if (!base || base->GetBoneCount() != 1u) return std::nullopt;
	const auto pose = base->CopySkeleton();
	pose->UpdateTransforms(0.0f, true);
	const XMMATRIX skin = pose->GetInverseBindMatrices()[0] * pose->GetBoneMatrices()[0];
	return XMVectorGetX(XMVector3Transform(XMVectorSet(1, 0, 0, 1), skin * part.localMatrix));
}

int Run(const fs::path& root)
{
	WriteSkinnedBuffer(root / "skinned.bin");
	WriteSkinnedGltf(root / "plain.gltf", json::object());
	WriteSkinnedGltf(root / "placed.gltf", { { "scale", json::array({ 2, 2, 2 }) }, { "translation", json::array({ 10, 0, 0 }) } });

	const auto plain = DrawnX(root / "plain.gltf");
	if (!rev::Control(plain && std::fabs(*plain - 1.0f) < 1.0e-3f, "a skinned mesh under an untransformed node keeps its rest shape"))
		return rev::kBroken;
	const auto placed = DrawnX(root / "placed.gltf");
	if (!rev::Control(placed.has_value(), "the same mesh under a scaled and moved node loads with its skin")) return rev::kBroken;
	if (std::fabs(*placed - 12.0f) > 1.0e-3f) { // 1 * 2 + 10, once
		std::printf("BUG asset-1: expected (1, 0, 0) at x = 12, got %g\n", *placed);
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main()
{
	return rev::Main("asset_skinned_gltf", Run);
}
