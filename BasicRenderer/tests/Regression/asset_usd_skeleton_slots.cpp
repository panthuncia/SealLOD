// An assembly whose skeletons move by themselves keeps them apart: each has a slot, what follows a skeleton is in its slot, and every
// cluster names bones of one slot. The renderer keeps posed geometry by the skinning row of a cluster's slot, so a cluster that read a
// second skeleton would be drawn from a frozen pose. Skeletons that follow another one share its slot.

#include "asset_usd_support.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>

#include <ORGClusterLOD/ClusterLODMergedMesh.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {
namespace fs = std::filesystem;

constexpr float kDistance = 40.0f; // between the models, along x

enum class Motion { Still, Animated, Trunk, Branch, AnimatedTrunk };

struct Model
{
	Motion motion = Motion::Trunk;
	int joints = 12;     // each with a flat grid that follows it, beside the grid before
	int place = 0;       // in kDistance
	const char* parent = "A";
	const char* name = "Rig";
};

std::string At(int x) { return "( (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (" + std::to_string(x) + ", 0, 0, 1) )"; }

std::string Repeat(int count, const std::string& value)
{
	std::string text;
	for (int i = 0; i < count; ++i) text += (i ? ", " : "") + value;
	return text;
}

std::string Prim(const Model& model)
{
	const std::string path = std::string("/Root/") + model.parent + "/" + model.name;
	const bool wind = model.motion == Motion::Trunk || model.motion == Motion::Branch || model.motion == Motion::AnimatedTrunk;
	std::string joints, binds, rests, bones, meshes;
	for (int i = 0; i < model.joints; ++i) {
		joints += (i ? ", \"J" : "\"J") + std::to_string(i) + "\"";
		binds += (i ? ", " : "") + At(i);
		bones += (i ? ", " : "") + std::to_string(i);
		meshes += "def Mesh \"Skin" + std::to_string(i) + "\" (\n    prepend apiSchemas = [\"SkelBindingAPI\"]\n)\n{\n    rel skel:skeleton = <" + path + "/Skel>\n"
			"    matrix4d primvars:skel:geomBindTransform = " + At(i) + "\n"
			"    int[] primvars:skel:jointIndices = [" + Repeat(25, std::to_string(i)) + "] (\n        elementSize = 1\n        interpolation = \"vertex\"\n    )\n"
			"    float[] primvars:skel:jointWeights = [" + Repeat(25, "1") + "] (\n        elementSize = 1\n        interpolation = \"vertex\"\n    )\n"
			+ asset::GridAttributes() + "}\n";
	}
	std::string text = std::string("def SkelRoot \"") + model.name + "\"\n{\n    double3 xformOp:translate = (" + std::to_string(model.place * kDistance) + ", 0, 0)\n"
		"    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n";
	if (wind) {
		text += std::string("    custom string unreal:dynamicWind:data = '{\"bIsEnabled\": true, \"simulationGroups\": [{\"bIsTrunkGroup\": ") +
			(model.motion != Motion::Branch ? "true" : "false") + "}], \"simulationGroupBones\": [{\"simulationGroupIndex\": 0, \"boneIndices\": [" + bones + "]}]}'\n";
	}
	text += "def Skeleton \"Skel\" (\n    prepend apiSchemas = [\"SkelBindingAPI\"]\n)\n{\n    uniform token[] joints = [" + joints + "]\n"
		"    uniform matrix4d[] bindTransforms = [" + binds + "]\n    uniform matrix4d[] restTransforms = [" + binds + "]\n";
	if (model.motion == Motion::Animated || model.motion == Motion::AnimatedTrunk) {
		text += "    rel skel:animationSource = <" + path + "/Skel/Move>\ndef SkelAnimation \"Move\"\n{\n    uniform token[] joints = [" + joints + "]\n"
			"    float3[] translations.timeSamples = {\n        0: [" + Repeat(model.joints, "(0, 0, 0)") + "],\n        24: [" + Repeat(model.joints, "(0, 1, 0)") + "],\n    }\n"
			"    quatf[] rotations = [" + Repeat(model.joints, "(1, 0, 0, 0)") + "]\n    half3[] scales = [" + Repeat(model.joints, "(1, 1, 1)") + "]\n}\n";
	}
	return text + "}\n" + meshes + "}\n";
}

// Models with the same parent must be neighbours.
std::string Stage(const std::vector<Model>& models)
{
	std::string text = asset::kUsdHeader;
	text.insert(text.find("    upAxis"), "    startTimeCode = 0\n    endTimeCode = 24\n    timeCodesPerSecond = 24\n");
	text += "def Xform \"Root\"\n{\n";
	for (std::size_t i = 0; i < models.size(); ++i) {
		if (i == 0u || std::string(models[i].parent) != models[i - 1u].parent) text += std::string(i ? "}\n" : "") + "def Xform \"" + models[i].parent + "\"\n{\n";
		text += Prim(models[i]);
	}
	return text + "}\n}\n";
}

std::shared_ptr<Mesh> Import(const char* name, const std::vector<Model>& models)
{
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false;
	USDLoader::InMemoryStageOptions options;
	options.sourceIdentifier = name;
	options.layerIdentifierHint = name;
	options.allowWholeAssetAssembly = true;
	options.requireWholeAssetAssembly = true;
	const auto payload = USDLoader::LoadImportedAssetFromUsdBytes(Stage(models), options, settings);
	return payload && payload->meshes.size() == 1u ? payload->meshes[0] : nullptr;
}

int Bug(const char* name, const char* what)
{
	std::printf("BUG asset-11: %s: %s\n", name, what);
	return rev::kBug;
}

// skeletonOfPlace: by model place, which of `bones` should move it. bones: how many each skeleton has, all different; the slots may have
// another order.
int Expect(const char* name, const std::vector<Model>& models, const std::vector<std::uint32_t>& skeletonOfPlace, const std::vector<std::uint32_t>& bones)
{
	const auto mesh = Import(name, models);
	if (!rev::Control(mesh != nullptr, "the asset imports as an assembly")) return rev::kBroken;
	const std::vector<MeshSkeletonSlot>& slots = mesh->GetSkeletonSlots();
	if (slots.size() != bones.size()) {
		std::printf("BUG asset-11: %s: expected %zu skeletons, got %zu\n", name, bones.size(), slots.size());
		return rev::kBug;
	}
	std::vector<std::uint32_t> slotOf(bones.size()); // by skeleton
	for (std::size_t s = 0; s < bones.size(); ++s) {
		const auto slot = std::ranges::find(slots, bones[s], [](const MeshSkeletonSlot& of) { return of.skeleton->GetBoneCount(); });
		if (slot == slots.end()) return Bug(name, "no skeleton has the bones of a model and of what follows it");
		slotOf[s] = static_cast<std::uint32_t>(slot - slots.begin());
		const std::size_t place = std::ranges::find(skeletonOfPlace, static_cast<std::uint32_t>(s)) - skeletonOfPlace.begin();
		// A slot is moved by its clips or by the wind, as the skeleton that it stands for says; the wind's are in their own space.
		const Motion motion = std::ranges::find(models, static_cast<int>(place), &Model::place)->motion;
		const bool wind = motion != Motion::Animated;
		if (slot->skeleton->HasWindSimulationGroups() != wind || (slot->skeleton->GetAnimationCount() != 0u) == wind) return Bug(name, "a skeleton is moved by the wrong thing");
		const float x = slots.size() > 1u && wind ? static_cast<float>(place) * kDistance : 0.0f;
		if (std::abs(slot->toRoot.row0.w - x) > 1.0e-3f || slot->InMeshSpace() != (x == 0.0f)) return Bug(name, "a skeleton is not where its model stands");
	}

	const org::clod::ClusterLODMergeCut top = org::clod::ExtractClusterLODMergeCut(
		*mesh->GetCLodAsset(), org::clod::CLOD_BRANCH_TRIANGLE, std::numeric_limits<float>::infinity(), {});
	if (!top.valid) {
		std::printf("BUG asset-11: %s: placements stay open at every distance: %s\n", name, top.reason.c_str());
		return rev::kBug;
	}
	std::vector<std::uint32_t> seen(skeletonOfPlace.size());
	if (!rev::Control(top.geometry.influences.size() == top.geometry.positions.size() && !top.geometry.positions.empty(), "the cut has bones")) return rev::kBroken;
	for (std::size_t v = 0; v < top.geometry.positions.size(); ++v) {
		const auto& at = top.geometry.positions[v];
		const std::size_t place = static_cast<std::size_t>((std::max)(at.x, 0.0f) / kDistance);
		if (place >= skeletonOfPlace.size()) return Bug(name, "geometry lies outside the models");
		const std::uint32_t slot = slotOf[skeletonOfPlace[place]];
		++seen[place];
		const org::clod::ClusterLODMergeInfluences& of = top.geometry.influences[v];
		for (std::size_t k = 0; k < of.joints.size(); ++k) {
			if (of.weights[k] <= 0.0f) continue;
			if (org::clod::CLodJointNameSlot({ of.joints[k] }) != slot) return Bug(name, "a vertex follows the skeleton of another model");
			if (org::clod::CLodJointNameJoint({ of.joints[k] }) >= slots[slot].skeleton->GetBoneCount()) return Bug(name, "a vertex names a bone that its skeleton does not have");
		}
		const DirectX::XMFLOAT4& sphere = slots[slot].sphere.sphere;
		if (slots.size() > 1u && std::hypot(at.x - sphere.x, at.y - sphere.y, at.z - sphere.z) > sphere.w + 1.0e-3f) return Bug(name, "a skeleton's bounds miss its geometry");
	}
	if (std::ranges::find(seen, 0u) != seen.end()) return Bug(name, "a model is not drawn from afar");
	return rev::kPass;
}

int Run(const fs::path&)
{
	using enum Motion;
	const auto second = [](Motion motion, int joints) { return Model{ .motion = motion, .joints = joints, .place = 1, .parent = "B" }; };
	if (const int result = Expect("slots_two_trees.usda", { { .joints = 12 }, second(Trunk, 16) }, { 0u, 1u }, { 12u, 16u })) return result;
	// A branch has no trunk: it follows the tree beside it in the stage, though the other one stands nearer.
	if (const int result = Expect("slots_branch_of_a_tree.usda",
			{ { .joints = 12 }, { .motion = Branch, .joints = 8, .place = 2, .name = "Twig" }, second(Trunk, 16) }, { 0u, 1u, 0u }, { 20u, 16u })) return result;
	if (const int result = Expect("slots_one_tree.usda", { { .joints = 12 }, second(Branch, 8) }, { 0u, 0u }, { 20u })) return result;
	if (const int result = Expect("slots_two_rigs.usda", { { .motion = Animated, .joints = 12 }, second(Animated, 16) }, { 0u, 1u }, { 12u, 16u })) return result;
	if (const int result = Expect("slots_rig_and_tree.usda", { { .motion = Animated, .joints = 12 }, second(Trunk, 16) }, { 0u, 1u }, { 12u, 16u })) return result;
	// The still model follows the tree that stands beside it in the stage.
	if (const int result = Expect("slots_tree_rig_and_still.usda",
			{ { .joints = 12 }, { .motion = Still, .joints = 8, .place = 2, .name = "Stump" }, second(Animated, 16) }, { 0u, 1u, 0u }, { 20u, 16u })) return result;
	// Of a skeleton with both, the wind is what moves it.
	if (const int result = Expect("slots_rig_and_animated_tree.usda", { { .motion = Animated, .joints = 12 }, second(AnimatedTrunk, 16) }, { 0u, 1u }, { 12u, 16u })) return result;
	if (const int result = Expect("slots_rig_and_still.usda", { { .motion = Animated, .joints = 12 }, second(Still, 8) }, { 0u, 0u }, { 20u })) return result;

	const auto equal = Import("slots_equal_trees.usda", { { .joints = 12 }, second(Trunk, 12) });
	if (!rev::Control(equal && equal->GetSkeletonSlots().size() == 2u, "two equal trees have two slots")) return rev::kBroken;
	// The wind simulates a type of skeleton once for all that stand alike.
	if (equal->GetSkeletonSlots()[0].skeleton != equal->GetSkeletonSlots()[1].skeleton) return Bug("slots_equal_trees.usda", "equal trees do not share a skeleton");
	return rev::kPass;
}
}

int main()
{
	return rev::Main("asset_usd_skeleton_slots", Run);
}
