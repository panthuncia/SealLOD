// KHR_materials_volume: the thickness is thicknessFactor times the green channel of thicknessTexture. It rides on the material's
// transmission, where the refracted path of a rasterized pixel ends.
// Exit codes: 0 pass, 1 the bug is there, 2 the setup or a control is broken. CPU only.

#include "rev_test_support.h"

#include "Assets/Import/GlTF/GlTFLoader.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"

#include <BasicRenderer/Assets/Material.h>

#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Graph/MaterialReference.h>
#include <ORGMaterials/MaterialKinds.h>
#include <ORGMaterials/Slab/SlabKinds.h>
#include <ORGMaterials/Slab/SlabTables.h>

#include <array>
#include <optional>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
namespace graph = org::materials::graph;
namespace slab = org::materials::slab;

void Replace(std::string& text, const std::string& from, const std::string& to)
{
	const std::size_t at = text.find(from);
	if (at == std::string::npos) throw std::runtime_error("the grid's JSON has no " + from);
	text.replace(at, from.size(), to);
}

// The transmission's thickness for a thickness factor of 0.4, every texel's green being `green`.
double Thickness(const fs::path& path, bool textured, double green)
{
	std::string json = rev::GridGltfJson(path.stem().string() + ".bin", "[0.5,0.5,0.5,1]");
	Replace(json, "\"metallicFactor\":0}}]", std::string("\"metallicFactor\":0},\"extensions\":{\"KHR_materials_transmission\":{\"transmissionFactor\":1},"
		"\"KHR_materials_volume\":{\"thicknessFactor\":0.4,\"attenuationDistance\":1,\"attenuationColor\":[0.5,0.8,0.9]") +
		(textured ? ",\"thicknessTexture\":{\"index\":0}" : "") + "}}}]");
	if (textured) Replace(json, "\"scene\":0,", "\"scene\":0,\"textures\":[{\"source\":0}],\"images\":[{\"uri\":\"thickness.png\"}],");
	std::ofstream(path, std::ios::trunc) << json;
	rev::WriteGridBuffer(path.parent_path() / (path.stem().string() + ".bin"), false);
	// The header of an 8-bit RGB PNG. No pixels: only headers are read here.
	constexpr std::array<unsigned char, 33> kPng{ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 4, 0, 0, 0, 4, 8, 2,
		0, 0, 0, 0, 0, 0, 0 };
	std::ofstream(path.parent_path() / "thickness.png", std::ios::binary | std::ios::trunc)
		.write(reinterpret_cast<const char*>(kPng.data()), static_cast<std::streamsize>(kPng.size()));

	const std::vector<MaterialGraphSource> sources = GlTFLoader::MaterialGraphSourcesOfFile(path.string());
	if (sources.size() != 1u) throw std::runtime_error("one material expected");
	const br::materials::MaterialDescriptionGraph built = br::materials::BuildMaterialGraphSourceGraph(sources[0]);
	if (!built.error.empty()) throw std::runtime_error("the material does not build: " + built.error);
	graph::ProviderRegistry providers;
	graph::RegisterHostProviders(providers);
	const graph::LinkResult link = graph::Link(built.graph, providers);
	graph::ReferenceInputs inputs;
	inputs.texels = [green](const graph::TextureQuery& q) -> std::optional<std::array<double, 4>> {
		if (q.file.empty()) return std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 }; // an absent texture
		return std::array<double, 4>{ 0.9, green, 0.7, 1.0 };
	};
	graph::MaterialReference reference(built.graph, link, inputs, &slab::BakedSlabTables());
	const graph::ReferenceMaterial material = reference.EvaluateMaterial();
	if (material.proxy) throw std::runtime_error("the material does not evaluate");
	for (const auto& closure : material.closures) {
		for (const slab::SurfaceExtension& extension : closure.extensions) {
			if (extension.kind == slab::SpecularTransmissionExtension().Id()) return slab::ScaledInterior(extension).thickness;
		}
	}
	throw std::runtime_error("the material does not transmit");
}

int Run(const fs::path& root)
{
	org::materials::RegisterBuiltInExtensionKinds();
	if (!rev::Control(std::fabs(Thickness(root / "factor.gltf", false, 0.5) - 0.4) < 1e-3, "without a texture the thickness is the factor")) return rev::kBroken;
	int result = rev::kPass;
	if (const double half = Thickness(root / "half.gltf", true, 0.5); std::fabs(half - 0.2) > 1e-3) {
		std::printf("BUG W235: thicknessFactor 0.4 with a green texel of 0.5: expected 0.2, got %g\n", half);
		result = rev::kBug;
	}
	// 0 is the value of an unstated thickness, so an empty texel gives one that is only near it.
	if (const double none = Thickness(root / "none.gltf", true, 0.0); !(none > 0.0 && none < 1e-3)) {
		std::printf("BUG W235: thicknessFactor 0.4 with a green texel of 0: expected a thickness just above 0, got %g\n", none);
		result = rev::kBug;
	}
	return result;
}
}

int main() { return rev::Main("dw235_gltf_thickness", Run); }
