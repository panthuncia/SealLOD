// The channels of one glTF animation share its time line (glTF 2.0, 3.11 and appendix C): one whose keys end early holds its last value
// until the animation ends. CPU only.

#include "rev_test_support.h"

#include "Assets/Import/GlTF/GlTFLoader.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>

#include <nlohmann/json.hpp>

#include <DirectXMath.h>

namespace {
using nlohmann::json;
namespace fs = std::filesystem;

// The grid skinned to joint 0 of two root joints. Joint 0 moves from x = 0 to 1 in the first second, joint 1 from 0 to 2 in two seconds.
void WriteAnimated(const fs::path& gltf, const fs::path& bin)
{
	rev::WriteGridBuffer(bin, false);
	json file = json::parse(rev::GridGltfJson(bin.filename().string(), "[1,1,1,1]"));
	std::size_t offset = file["buffers"][0]["byteLength"].get<std::size_t>();
	std::ofstream out(bin, std::ios::binary | std::ios::app);
	// Adds an accessor over these bytes; returns its index.
	const auto add = [&](const auto& values, int componentType, int count, const char* type, json bounds = json::object()) {
		const std::size_t size = values.size() * sizeof(values[0]);
		out.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(size));
		file["bufferViews"].push_back({ { "buffer", 0 }, { "byteOffset", offset }, { "byteLength", size } });
		offset += size;
		bounds["bufferView"] = file["bufferViews"].size() - 1u;
		bounds["componentType"] = componentType;
		bounds["count"] = count;
		bounds["type"] = type;
		file["accessors"].push_back(std::move(bounds));
		return file["accessors"].size() - 1u;
	};
	std::vector<float> weights;
	for (int i = 0; i < 25; ++i) weights.insert(weights.end(), { 1.0f, 0.0f, 0.0f, 0.0f });
	auto& attributes = file["meshes"][0]["primitives"][0]["attributes"];
	attributes["JOINTS_0"] = add(std::vector<std::uint8_t>(100, std::uint8_t(0)), 5121, 25, "VEC4");
	attributes["WEIGHTS_0"] = add(weights, 5126, 25, "VEC4");
	json samplers = json::array(), channels = json::array();
	for (int joint = 0; joint < 2; ++joint) {
		const float end = joint == 0 ? 1.0f : 2.0f;
		const auto times = add(std::vector<float>{ 0.0f, end }, 5126, 2, "SCALAR", { { "min", json::array({ 0.0f }) }, { "max", json::array({ end }) } });
		const auto values = add(std::vector<float>{ 0.0f, 0.0f, 0.0f, end, 0.0f, 0.0f }, 5126, 2, "VEC3");
		samplers.push_back({ { "input", times }, { "output", values }, { "interpolation", "LINEAR" } });
		channels.push_back({ { "sampler", joint }, { "target", { { "node", joint + 1 }, { "path", "translation" } } } });
	}
	file["animations"] = json::array({ json{ { "name", "move" }, { "samplers", samplers }, { "channels", channels } } });
	file["buffers"][0]["byteLength"] = offset;
	file["skins"] = json::array({ json{ { "joints", json::array({ 1, 2 }) } } });
	file["nodes"] = json::array({ json{ { "mesh", 0 }, { "skin", 0 } }, json{ { "name", "short" } }, json{ { "name", "long" } } });
	file["scenes"][0]["nodes"] = json::array({ 0, 1, 2 });
	std::ofstream(gltf) << file.dump();
}

int Run(const fs::path& root)
{
	WriteAnimated(root / "animated.gltf", root / "animated.bin");
	const auto payload = GlTFLoader::LoadImportedAssetFromFile((root / "animated.gltf").string());
	const auto base = payload && payload->meshes.size() == 1u ? payload->meshes[0]->GetBaseSkin() : nullptr;
	if (!rev::Control(base && base->GetBoneCount() == 2u && base->GetAnimationCount() == 1u, "the mesh has two joints and one animation"))
		return rev::kBroken;
	const auto pose = base->CopySkeleton();
	pose->SetAnimation(0);
	const auto x = [&](std::size_t joint) { return DirectX::XMVectorGetX(pose->GetBoneMatrices()[joint].r[3]); };
	pose->UpdateTransforms(0.5f);
	if (!rev::Control(std::fabs(x(0) - 0.5f) < 1e-3f && std::fabs(x(1) - 0.5f) < 1e-3f, "after half a second both joints are at x = 0.5"))
		return rev::kBroken;
	pose->UpdateTransforms(1.0f);
	if (!rev::Control(std::fabs(x(1) - 1.5f) < 1e-3f, "after 1.5 seconds the long channel is at x = 1.5")) return rev::kBroken;
	if (std::fabs(x(0) - 1.0f) > 1e-3f) {
		std::printf("BUG import-F5: expected the short channel to hold x = 1 at 1.5 s of a 2 s animation, got %g\n", x(0));
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main()
{
	return rev::Main("import8_gltf_channel_lengths", Run);
}
