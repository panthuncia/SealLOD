// A skinned USD mesh with a SkelAnimation. Cases: "assembly", the default import must keep the animation; "joint_order", the values are in
// the order of the animation's own joints (UsdSkelAnimation: "joints ... the ordering of joints in this animation"), which need not be the
// skeleton's; "stage_time", the animation runs over the stage's time range; "inherited_source", an animation bound to an ancestor;
// "default_values", one without time samples; "rest_pose", a joint the animation leaves out is at its rest transform. CPU only.

#include "asset_usd_support.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>

#include <DirectXMath.h>

namespace {
// Joints A and B, both roots; by default the animation holds A at x = 5 and B at x = 1 and lists them as the skeleton does.
struct Rig
{
	std::string joints = "[\"A\", \"B\"]";
	std::string translations = "float3[] translations.timeSamples = { 0: [(5, 0, 0), (1, 0, 0)], 24: [(5, 0, 0), (1, 0, 0)] }";
	std::string stageRange;     // extra stage metadata
	std::string rest;           // the skeleton's restTransforms; empty: as the bind transforms
	int animated = 2;           // joints in the animation
	bool sourceOnRoot = false;  // the animation is bound to the SkelRoot
};

std::string Animated(const Rig& rig)
{
	const std::string api = " (\n    prepend apiSchemas = [\"SkelBindingAPI\"]\n)";
	const std::string identity = "( (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 1) )", two = "[" + identity + ", " + identity + "]";
	const std::string source = "    rel skel:animationSource = </Root/Skel/Move>\n";
	std::string header = asset::kUsdHeader;
	header.insert(header.find("    upAxis"), rig.stageRange);
	std::string indices, weights;
	for (int i = 0; i < 25; ++i) {
		indices += i ? ", 0" : "0";
		weights += i ? ", 1" : "1";
	}
	return header + "def SkelRoot \"Root\"" + api + "\n{\n" + (rig.sourceOnRoot ? source : "") + "def Skeleton \"Skel\"" + api + "\n{\n    uniform token[] joints = [\"A\", \"B\"]\n"
		"    uniform matrix4d[] bindTransforms = " + two + "\n    uniform matrix4d[] restTransforms = " + (rig.rest.empty() ? two : rig.rest) + "\n"
		+ (rig.sourceOnRoot ? "" : source) +
		"def SkelAnimation \"Move\"\n{\n    uniform token[] joints = " + rig.joints + "\n    " + rig.translations + "\n    quatf[] rotations = "
		+ (rig.animated == 2 ? "[(1, 0, 0, 0), (1, 0, 0, 0)]\n    half3[] scales = [(1, 1, 1), (1, 1, 1)]" : "[(1, 0, 0, 0)]\n    half3[] scales = [(1, 1, 1)]") +
		"\n}\n}\n"
		"def Mesh \"Skin\"" + api + "\n{\n    rel skel:skeleton = </Root/Skel>\n"
		"    int[] primvars:skel:jointIndices = [" + indices + "] (\n        elementSize = 1\n        interpolation = \"vertex\"\n    )\n"
		"    float[] primvars:skel:jointWeights = [" + weights + "] (\n        elementSize = 1\n        interpolation = \"vertex\"\n    )\n"
		+ asset::GridAttributes() + "}\n}\n";
}

std::shared_ptr<Skeleton> ImportSkeleton(const char* name, const Rig& rig, bool assembly)
{
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false;
	USDLoader::InMemoryStageOptions options;
	options.sourceIdentifier = name;
	options.layerIdentifierHint = name;
	options.allowWholeAssetAssembly = assembly;
	const auto payload = USDLoader::LoadImportedAssetFromUsdBytes(Animated(rig), options, settings);
	if (!payload || payload->meshes.size() != 1u || !payload->meshes[0]) return nullptr;
	return payload->meshes[0]->GetBaseSkin();
}

// The animated x of a joint (0 is A, 1 is B) some seconds into the animation.
float AnimatedX(const std::shared_ptr<Skeleton>& base, std::size_t joint = 0, float seconds = 0.5f)
{
	if (!base || base->GetAnimationCount() != 1u || base->GetBoneCount() != 2u) return NAN;
	const auto pose = base->CopySkeleton();
	pose->SetAnimation(0);
	pose->UpdateTransforms(seconds, true);
	return DirectX::XMVectorGetX(pose->GetBoneMatrices()[joint].r[3]);
}

int Assembly()
{
	const auto meshes = ImportSkeleton("import_animation_meshes.usda", {}, false);
	if (!rev::Control(meshes && meshes->GetAnimationCount() == 1u, "the per-mesh import has the animation")) return rev::kBroken;
	const auto assembly = ImportSkeleton("import_animation_assembly.usda", {}, true);
	if (!rev::Control(assembly != nullptr, "the default import has the skeleton")) return rev::kBroken;
	if (assembly->GetAnimationCount() != 1u) {
		std::printf("BUG import-F7: expected 1 animation on the default import's skeleton, got %zu\n", assembly->GetAnimationCount());
		return rev::kBug;
	}
	// The wind poses a skeleton with wind groups, whatever its animations say.
	if (const float x = AnimatedX(assembly); !(std::fabs(x - 5.0f) < 1e-3f) || assembly->HasWindSimulationGroups()) {
		std::printf("BUG import-F7: expected the default import to put joint A at x = 5 without wind groups, got %g, %s\n", x,
			assembly->HasWindSimulationGroups() ? "wind groups" : "no wind groups");
		return rev::kBug;
	}
	return rev::kPass;
}

int JointOrder()
{
	const float same = AnimatedX(ImportSkeleton("import_joints_same.usda", {}, false));
	if (!rev::Control(std::fabs(same - 5.0f) < 1e-3f, "with the skeleton's order joint A is at x = 5")) return rev::kBroken;
	const float other = AnimatedX(ImportSkeleton("import_joints_other.usda",
		{ .joints = "[\"B\", \"A\"]", .translations = "float3[] translations.timeSamples = { 0: [(1, 0, 0), (5, 0, 0)], 24: [(1, 0, 0), (5, 0, 0)] }" }, false));
	if (!(std::fabs(other - 5.0f) < 1e-3f)) {
		std::printf("BUG import-F11: expected joint A at x = 5 when the animation lists B first, got %g\n", other);
		return rev::kBug;
	}
	return rev::kPass;
}

// A pose that must come out at some x; the control is the plain rig's.
int Pose(const char* what, const char* file, const Rig& rig, std::size_t joint, float seconds, float expected)
{
	if (!rev::Control(std::fabs(AnimatedX(ImportSkeleton("import_pose_control.usda", {}, false)) - 5.0f) < 1e-3f, "the plain animation puts joint A at x = 5"))
		return rev::kBroken;
	const float x = AnimatedX(ImportSkeleton(file, rig, false), joint, seconds);
	if (!(std::fabs(x - expected) < 1e-3f)) {
		std::printf("BUG import-F11: %s: expected x = %g, got %g\n", what, expected, x);
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main(int argc, char** argv)
{
	const std::string name = argc > 1 ? argv[1] : "";
	return rev::Main("import_usd_skeleton", [&](const std::filesystem::path&) {
		if (name == "assembly") return Assembly();
		if (name == "joint_order") return JointOrder();
		if (name == "stage_time")
			return Pose("one second into frames 100-148 of a move from 0 to 2", "import_stage_time.usda",
				{ .translations = "float3[] translations.timeSamples = { 100: [(0, 0, 0), (1, 0, 0)], 148: [(2, 0, 0), (1, 0, 0)] }",
					.stageRange = "    startTimeCode = 100\n    endTimeCode = 148\n    timeCodesPerSecond = 24\n" }, 0, 1.0f, 1.0f);
		if (name == "inherited_source") return Pose("an animation bound to the SkelRoot", "import_inherited.usda", { .sourceOnRoot = true }, 0, 0.5f, 5.0f);
		if (name == "default_values")
			return Pose("an animation without time samples", "import_default_values.usda", { .translations = "float3[] translations = [(5, 0, 0), (1, 0, 0)]" },
				0, 0.5f, 5.0f);
		if (name == "rest_pose")
			return Pose("joint B, resting at x = 3 and not animated", "import_rest_pose.usda",
				{ .joints = "[\"A\"]", .translations = "float3[] translations = [(5, 0, 0)]",
					.rest = "[( (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 1) ), ( (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (3, 0, 0, 1) )]",
					.animated = 1 }, 1, 0.5f, 3.0f);
		std::printf("CONTROL BROKEN: no such case\n");
		return rev::kBroken;
	});
}
