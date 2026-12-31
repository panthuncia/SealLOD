// The skinned meshes of a USD asset merge into shared far geometry that keeps their bones. A part has the UV sets that its material reads,
// so one that nothing reads neither keeps placements apart nor costs its bytes. Joints that arrays alone put into wind groups keep them.

#include "asset_usd_support.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>

#include <ORGClusterLOD/ClusterLODMergedMesh.h>

#include <limits>
#include <set>

namespace {
namespace fs = std::filesystem;

constexpr int kSkins = 16;

std::string Row(int x) { return "( (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (" + std::to_string(x) + ", 0, 0, 1) )"; }

// A row of flat grids beside each other, each following a joint of its own, with a second UV set. uvSet: the one the material's texture reads.
std::string Model(const char* uvSet)
{
	std::string joints, transforms, restTransforms, meshes;
	for (int i = 0; i < kSkins; ++i) {
		joints += (i ? ", \"J" : "\"J") + std::to_string(i) + "\"";
		transforms += (i ? ", " : "") + Row(i);
		std::string indices, weights, uvs;
		for (int v = 0; v < 25; ++v) {
			indices += (v ? ", " : "") + std::to_string(i);
			weights += v ? ", 1" : "1";
			uvs += (v ? ", (" : "(") + std::to_string(v % 5) + ", " + std::to_string(v / 5) + ")";
		}
		meshes += "def Mesh \"Skin" + std::to_string(i) + "\" (\n    prepend apiSchemas = [\"SkelBindingAPI\", \"MaterialBindingAPI\"]\n)\n{\n"
			"    rel skel:skeleton = </Root/Skel>\n    rel material:binding = </Root/Bark>\n"
			"    matrix4d primvars:skel:geomBindTransform = " + Row(i) + "\n"
			"    int[] primvars:skel:jointIndices = [" + indices + "] (\n        elementSize = 1\n        interpolation = \"vertex\"\n    )\n"
			"    float[] primvars:skel:jointWeights = [" + weights + "] (\n        elementSize = 1\n        interpolation = \"vertex\"\n    )\n"
			"    texCoord2f[] primvars:second = [" + uvs + "] (\n        interpolation = \"vertex\"\n    )\n" + asset::GridAttributes() + "}\n";
	}
	return std::string(asset::kUsdHeader) + "def SkelRoot \"Root\"\n{\ndef Skeleton \"Skel\"\n{\n    uniform token[] joints = [" + joints + "]\n"
		"    uniform matrix4d[] bindTransforms = [" + transforms + "]\n    uniform matrix4d[] restTransforms = [" + transforms + "]\n"
		"    token[] unreal:dynamicWind:jointNames = [\"J1\", \"J2\"]\n    int[] unreal:dynamicWind:jointSimulationGroups = [0, 3]\n}\n"
		"def Material \"Bark\"\n{\n    token outputs:surface.connect = </Root/Bark/Surface.outputs:surface>\n"
		"    def Shader \"Surface\"\n    {\n        uniform token info:id = \"UsdPreviewSurface\"\n"
		"        color3f inputs:diffuseColor.connect = </Root/Bark/Texture.outputs:rgb>\n        token outputs:surface\n    }\n"
		"    def Shader \"Texture\"\n    {\n        uniform token info:id = \"UsdUVTexture\"\n        asset inputs:file = @bark.png@\n"
		"        float2 inputs:st.connect = </Root/Bark/Reader.outputs:result>\n        float3 outputs:rgb\n    }\n"
		"    def Shader \"Reader\"\n    {\n        uniform token info:id = \"UsdPrimvarReader_float2\"\n        string inputs:varname = \"" + uvSet + "\"\n"
		"        float2 outputs:result\n    }\n}\n" + meshes + "}\n";
}

int Expect(const char* name, const char* uvSet, std::uint32_t moreUvSets)
{
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false;
	USDLoader::InMemoryStageOptions options;
	options.sourceIdentifier = name;
	options.layerIdentifierHint = name;
	options.allowWholeAssetAssembly = true;
	options.requireWholeAssetAssembly = true;
	const auto payload = USDLoader::LoadImportedAssetFromUsdBytes(Model(uvSet), options, settings);
	if (!rev::Control(payload && payload->meshes.size() == 1u, "the asset imports as an assembly")) return rev::kBroken;
	// No portal part is given, so the coarsest cut can be read only if no portal is open in it.
	const org::clod::ClusterLODMergeCut top = org::clod::ExtractClusterLODMergeCut(
		*payload->meshes[0]->GetCLodAsset(), org::clod::CLOD_BRANCH_TRIANGLE, std::numeric_limits<float>::infinity(), {});
	if (!top.valid) {
		std::printf("BUG asset-10: %s: placements stay open at every distance: %s\n", name, top.reason.c_str());
		return rev::kBug;
	}
	std::set<std::uint32_t> joints;
	for (const org::clod::ClusterLODMergeInfluences& of : top.geometry.influences) {
		for (std::size_t k = 0; k < of.joints.size(); ++k) {
			if (of.weights[k] > 0.0f) joints.insert(of.joints[k]);
		}
	}
	if (joints.size() != kSkins || top.geometry.moreUvSets != moreUvSets) {
		std::printf("BUG asset-10: %s: expected %d joints and %u further UV sets, got %zu and %u\n", name, kSkins, moreUvSets, joints.size(), top.geometry.moreUvSets);
		return rev::kBug;
	}
	const std::shared_ptr<Skeleton> skeleton = payload->meshes[0]->GetBaseSkin();
	if (!rev::Control(skeleton != nullptr, "the asset has a skeleton")) return rev::kBroken;
	std::multiset<std::uint32_t> profileGroups;
	const auto& groups = skeleton->GetDynamicWindMetadata().groups;
	for (const std::uint32_t group : skeleton->GetWindSimulationGroupIndices()) {
		if (group < groups.size()) profileGroups.insert(groups[group].profileGroupId);
	}
	if (profileGroups != std::multiset<std::uint32_t>{ 0u, 3u }) {
		std::printf("BUG motion-wind: %s: two joints are in wind groups 0 and 3 of the file, %zu are in one after import: the wind leaves it still\n",
			name, profileGroups.size());
		return rev::kBug;
	}
	return rev::kPass;
}

int Run(const fs::path&)
{
	if (const int result = Expect("asset_merge_first_set.usda", "st", 0u)) return result;
	return Expect("asset_merge_second_set.usda", "second", 1u);
}
}

int main()
{
	return rev::Main("asset_usd_skinned_merge", Run);
}
