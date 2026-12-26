// KHR_materials_ior's index 0 is not an index: the extension gives it the meaning "the Fresnel term is 1", for materials converted from
// specular-glossiness, whose F0 is then specularColorFactor (times specularFactor). A glTF material with ior 0 reflects that much.
//
// Expected values: KHR_materials_ior ("a value of 0 ... the Fresnel term evaluates to 1") with KHR_materials_specular's
// F0 = min(((ior - 1) / (ior + 1))^2 * specularColorFactor, 1) * specularFactor, the first factor 1 for index 0.
//
// Exit codes: 0 pass, 1 the bug is there, 2 the setup or a control is broken. CPU only.

#include "rev_test_support.h"

#include "Assets/Import/GlTF/GlTFLoader.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"

#include <BasicRenderer/Assets/Material.h>

#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Graph/MaterialReference.h>

#include <array>
#include <optional>

namespace {
namespace fs = std::filesystem;
namespace graph = org::materials::graph;

// The green F0 of the material's one closure, as the reference evaluates the graph its program is generated from; < 0 on failure.
double ImportedF0(const fs::path& path, const std::string& extensions)
{
	// The grid's file with the extensions added to its one material.
	std::string json = rev::GridGltfJson(path.stem().string() + ".bin", "[0.5,0.5,0.5,1]");
	const std::string end = "\"metallicFactor\":0}}]";
	const std::size_t at = json.find(end);
	if (at == std::string::npos) return -1.0;
	json.replace(at, end.size(), "\"metallicFactor\":0},\"extensions\":{" + extensions + "}}]");
	std::ofstream(path, std::ios::trunc) << json;
	rev::WriteGridBuffer(path.parent_path() / (path.stem().string() + ".bin"), false);

	const std::vector<MaterialGraphSource> sources = GlTFLoader::MaterialGraphSourcesOfFile(path.string());
	if (sources.size() != 1u) return -1.0;
	const br::materials::MaterialDescriptionGraph built = br::materials::BuildMaterialGraphSourceGraph(sources[0]);
	graph::ProviderRegistry providers;
	graph::RegisterHostProviders(providers);
	const graph::LinkResult link = graph::Link(built.graph, providers);
	if (link.proxy) return -1.0;
	graph::ReferenceInputs inputs;
	inputs.texels = [](const graph::TextureQuery&) -> std::optional<std::array<double, 4>> { return std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 }; }; // absent textures read white
	graph::MaterialReference reference(built.graph, link, inputs);
	const graph::ReferenceMaterial material = reference.EvaluateMaterial();
	if (material.proxy || material.form.closures.size() != 1u) return -1.0;
	return material.form.closures[0].parameters.f0.y;
}

int Run(const fs::path& root)
{
	const double plain = ImportedF0(root / "plain.gltf", "\"KHR_materials_ior\":{\"ior\":1.5}");
	const double diamond = ImportedF0(root / "diamond.gltf", "\"KHR_materials_ior\":{\"ior\":2.42}");
	std::printf("F0 at ior 1.5: %g, at 2.42: %g\n", plain, diamond);
	if (!rev::Control(std::fabs(plain - 0.04) < 1e-4 && std::fabs(diamond - 0.172397) < 1e-3, "an index gives its reflectance")) return rev::kBroken;

	const double converted = ImportedF0(root / "converted.gltf",
		"\"KHR_materials_ior\":{\"ior\":0},\"KHR_materials_specular\":{\"specularColorFactor\":[0.6,0.6,0.6]}");
	if (!(std::fabs(converted - 0.6) < 1e-2)) {
		std::printf("BUG material-3: ior 0 with a specular colour of 0.6: expected F0 0.6, got %g\n", converted);
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main() { return rev::Main("material_gltf_ior", Run); }
