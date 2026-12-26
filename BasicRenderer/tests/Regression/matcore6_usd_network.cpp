// Review round 6, area matcore: what the USD importer's network reader (USDMaterialNetwork.cpp) and its lowering say about colour spaces
// and lengths. One case per process: matcore6_usd_network <2|3|4|5>.
// Exit codes: 0 pass, 1 the bug is there, 2 the setup or a control is broken. CPU only: textures are requested, never loaded.

#include "rev_test_support.h"

#include "Assets/Import/USD/USDImportState.h"
#include "Assets/Import/USD/USDMaterialNetwork.h"
#include "Assets/Import/USD/USDMaterialShaders.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"

#include <ORGMaterials/Graph/MaterialGraph.h>
#include <ORGMaterials/Graph/MaterialNodeDefs.h>
#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Graph/MaterialReference.h>

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>

#include <array>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace {
namespace graph = org::materials::graph;

// A material M whose surface shader has the definition and inputs given; `image`, when it names one, is an image node I.
std::string MaterialText(const std::string& surface, const std::string& inputs, const std::string& image = {}, const std::string& type = {},
	const std::string& space = {})
{
	std::string text = "def Material \"M\"\n{\n    token outputs:mtlx:surface.connect = </M/S.outputs:surface>\n"
		"    def Shader \"S\"\n    {\n        uniform token info:id = \"" + surface + "\"\n" + inputs + "        token outputs:surface\n    }\n";
	if (!image.empty()) {
		text += "    def Shader \"I\"\n    {\n        uniform token info:id = \"" + image + "\"\n        asset inputs:file = @./t.png@" +
			(space.empty() ? std::string() : " (\n            colorSpace = \"" + space + "\"\n        )") + "\n        " + type + " outputs:out\n    }\n";
	}
	return text + "}\n";
}

MaterialGraphSource Read(const pxr::UsdStageRefPtr& stage)
{
	std::string why;
	std::optional<MaterialGraphSource> source = USDLoader::ReadMaterialNetwork(pxr::UsdShadeMaterial(stage->GetPrimAtPath(pxr::SdfPath("/M"))), &why);
	if (!source || source->kind != MaterialGraphSourceKind::Network) throw std::runtime_error("the material does not read as a network: " + why);
	source->row = std::make_shared<const MaterialDescription>();
	return *source;
}

pxr::UsdStageRefPtr Stage(const std::string& material, const std::string& metresPerUnit = "1")
{
	const pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
	if (!stage->GetRootLayer()->ImportFromString("#usda 1.0\n(\n    metersPerUnit = " + metresPerUnit + "\n)\n" + material)) throw std::runtime_error("the stage does not parse");
	return stage;
}

constexpr const char* kOpenPbr = "ND_open_pbr_surface_surfaceshader";

// matcore-2. Colour spaces convert color3 and color4 only (MaterialX specification, "Color Spaces and Color Management Systems"), as the
// program reads the file (FileColorSpaceFor, MaterialProcedurals.cpp): an ND_image_float decodes nothing, so its texture has no sRGB view.
int DataImage(const std::filesystem::path&)
{
	const auto srgb = [](const std::string& material) {
		const std::vector<USDLoader::MaterialNetworkImage> images = USDLoader::MaterialNetworkImages(Read(Stage(material)).network);
		if (images.size() != 1u) throw std::runtime_error("one image expected");
		return images[0].srgb;
	};
	const std::string colour = "        color3f inputs:base_color.connect = </M/I.outputs:out>\n";
	const std::string scalar = "        float inputs:specular_roughness.connect = </M/I.outputs:out>\n";
	if (!rev::Control(srgb(MaterialText(kOpenPbr, colour, "ND_image_color3", "color3f", "srgb_texture")), "a colour image tagged srgb_texture is sRGB") ||
		!rev::Control(!srgb(MaterialText(kOpenPbr, scalar, "ND_image_float", "float")), "an untagged roughness image is data")) return rev::kBroken;
	if (srgb(MaterialText(kOpenPbr, scalar, "ND_image_float", "float", "srgb_texture"))) {
		std::printf("BUG matcore-2: a roughness image (ND_image_float) tagged srgb_texture: expected data, got an sRGB texture\n");
		return rev::kBug;
	}
	return rev::kPass;
}

// matcore-3. The colour space the program reads the material's one image in, from the file on disk to the graph.
std::optional<graph::ColorSpace> ImageSpace(const std::filesystem::path& root, const std::string& space)
{
	std::filesystem::create_directories(root);
	// The header of an 8-bit RGB PNG. No pixels: only headers are read here.
	constexpr std::array<unsigned char, 33> kPng{ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 4, 0, 0, 0, 4, 8, 2,
		0, 0, 0, 0, 0, 0, 0 };
	std::ofstream(root / "t.png", std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(kPng.data()), static_cast<std::streamsize>(kPng.size()));
	std::ofstream(root / "m.usda", std::ios::trunc) << "#usda 1.0\n\n"
		<< MaterialText(kOpenPbr, "        color3f inputs:base_color.connect = </M/I.outputs:out>\n", "ND_image_color3", "color3f", space);
	const pxr::UsdStageRefPtr stage = pxr::UsdStage::Open((root / "m.usda").generic_string());
	if (!stage) throw std::runtime_error("the scene does not open");
	USDLoader::loadingCache.Clear();
	USDLoader::loadingCache.textureSearchRoots = { root.string() };
	MaterialGraphSource source = Read(stage);
	USDLoader::LoadMaterialGraphSourceTextures(source, stage, true);
	USDLoader::loadingCache.Clear();
	if (source.textures.size() != 1u) throw std::runtime_error("the texture is not requested");
	const br::materials::MaterialDescriptionGraph built = br::materials::BuildMaterialGraphSourceGraph(source);
	if (!built.error.empty()) throw std::runtime_error("the network does not build: " + built.error);
	for (const graph::Node& node : built.graph.body.nodes) {
		if (node.cls == graph::NodeClass::Value && graph::GetNodeDef(node.def).node == "image") return node.colorSpace;
	}
	return std::nullopt;
}

int DeclaredSpace(const std::filesystem::path& root)
{
	const auto srgb = ImageSpace(root / "srgb", "srgb_texture");
	if (!rev::Control(srgb == graph::ColorSpace::SrgbRec709, "an image tagged srgb_texture is read as sRGB")) return rev::kBroken;
	int result = rev::kPass;
	for (const char* name : { "acescg", "g22_rec709" }) {
		const std::optional<graph::ColorSpace> expected = graph::ParseColorSpace(name);
		if (!rev::Control(expected && !graph::IsIdentityColorSpace(*expected), "the graph knows the space")) return rev::kBroken;
		const auto got = ImageSpace(root / name, name);
		if (got == expected) continue;
		std::printf("BUG matcore-3: an image tagged %s: expected colour space %d, got %d (%d is linear Rec.709)\n", name, static_cast<int>(*expected),
			got ? static_cast<int>(*got) : -1, static_cast<int>(graph::ColorSpace::LinRec709));
		result = rev::kBug;
	}
	return result;
}

// matcore-4. The diffuse albedo of a material with a constant base colour, as the reference evaluates its program's graph.
double Albedo(const std::string& value)
{
	const MaterialGraphSource source = Read(Stage(MaterialText(kOpenPbr, "        color3f inputs:base_color = " + value + "\n        float inputs:base_weight = 1\n")));
	const br::materials::MaterialDescriptionGraph built = br::materials::BuildMaterialGraphSourceGraph(source);
	if (!built.error.empty()) throw std::runtime_error("the network does not build: " + built.error);
	graph::ProviderRegistry providers;
	graph::RegisterHostProviders(providers);
	const graph::LinkResult link = graph::Link(built.graph, providers);
	graph::MaterialReference reference(built.graph, link, graph::ReferenceInputs{});
	const graph::ReferenceMaterial material = reference.EvaluateMaterial();
	if (material.proxy || material.form.closures.empty()) throw std::runtime_error("the material does not evaluate");
	return material.form.closures[0].parameters.diffuseAlbedo.y;
}

int ConstantSpace(const std::filesystem::path&)
{
	// The sRGB decode of 0.5 (IEC 61966-2-1): ((0.5 + 0.055) / 1.055)^2.4 = 0.214041.
	const double encoded = Albedo("(0.5, 0.5, 0.5)"), linear = Albedo("(0.214041, 0.214041, 0.214041)");
	if (!rev::Control(encoded > linear + 0.1 && linear > 0.1, "a constant without a colour space is linear")) return rev::kBroken;
	const double tagged = Albedo("(0.5, 0.5, 0.5) (\n            colorSpace = \"srgb_texture\"\n        )");
	if (std::fabs(tagged - linear) < 1e-3) return rev::kPass;
	std::printf("BUG matcore-4: base_color 0.5 with colorSpace srgb_texture: expected the albedo of linear 0.214041, %g, got %g\n", linear, tagged);
	return rev::kBug;
}

// matcore-5. The surface's subsurface_radius input in metres; without one, the definition's own default, 1 (read as a metre).
double Radius(const std::string& surface, const std::string& inputs)
{
	const MaterialGraphSource source = Read(Stage(MaterialText(surface, inputs), "0.01"));
	for (const graph::ProceduralInput& in : source.network.nodes[0].inputs) {
		if (in.name == "subsurface_radius") return in.value.empty() ? -1.0 : in.value[0];
	}
	return 1.0;
}

int DefaultRadius(const std::filesystem::path&)
{
	const std::string on = "        float inputs:subsurface = 0.5\n";
	const char* surface = "ND_standard_surface_surfaceshader";
	if (!rev::Control(std::fabs(Radius(kOpenPbr, "        float inputs:subsurface_weight = 0.5\n") - 0.01) < 1e-9, "open_pbr_surface's default radius is one centimetre") ||
		!rev::Control(std::fabs(Radius(surface, on + "        color3f inputs:subsurface_radius = (1, 1, 1)\n") - 0.01) < 1e-9,
			"standard_surface's authored radius of 1 is one centimetre")) return rev::kBroken;
	const double radius = Radius(surface, on);
	if (std::fabs(radius - 0.01) < 1e-9) return rev::kPass;
	std::printf("BUG matcore-5: standard_surface's default radius (1) in a stage in centimetres: expected 0.01 m, got %g m\n", radius);
	return rev::kBug;
}
}

int main(int argc, char** argv)
{
	const std::string_view which = argc > 1 ? argv[1] : "";
	return rev::Main("matcore6_usd_network", [&](const std::filesystem::path& root) {
		if (which == "2") return DataImage(root);
		if (which == "3") return DeclaredSpace(root);
		if (which == "4") return ConstantSpace(root);
		if (which == "5") return DefaultRadius(root);
		std::printf("CONTROL BROKEN: name a case: 2, 3, 4 or 5\n");
		return rev::kBroken;
	});
}
