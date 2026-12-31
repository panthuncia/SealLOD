// The voxels of an alpha tested mesh show its drawn texels only, whichever file the material comes from: the test is read as the
// material states it (channel, factor, coordinate set, transform, address modes), and what it cuts out names the cache entry. Checked by
// where the cells' own texture coordinates are.

#include "asset_usd_support.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Assets/Import/GlTFGeometryExtractor.h>

#include <ORGClusterLOD/CLodCache.h>
#include <ORGClusterLOD/CLodPageDecoder.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <map>
#include <random>
#include <set>
#include <vector>

namespace {
namespace fs = std::filesystem;

constexpr int kCards = 4000, kTexels = 8;

struct Cards
{
	std::vector<float> positions, normals, uvs, mirroredUvs; // set 1 is (1 - u, v)
	std::vector<std::uint32_t> indices;
};

const Cards& Bush()
{
	static const Cards cards = [] {
		Cards made;
		std::mt19937 random(5u);
		std::uniform_real_distribution<float> place(-0.5f, 0.5f);
		const auto unit = [](std::array<float, 3> v) {
			const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
			return std::array{ v[0] / length, v[1] / length, v[2] / length };
		};
		const auto cross = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
			return std::array{ a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
		};
		for (std::uint32_t card = 0; card < kCards; ++card) {
			const std::array centre{ place(random), place(random), place(random) };
			const auto u = unit({ place(random), place(random), place(random) + 0.001f });
			const auto n = unit(cross(u, { place(random), place(random) + 0.001f, place(random) }));
			const auto v = cross(n, u);
			for (const auto& [a, b] : { std::pair{ 0.0f, 0.0f }, std::pair{ 1.0f, 0.0f }, std::pair{ 1.0f, 1.0f }, std::pair{ 0.0f, 1.0f } }) {
				for (std::size_t k = 0; k < 3u; ++k) {
					made.positions.push_back(centre[k] + ((a - 0.5f) * u[k] + (b - 0.5f) * v[k]) * 0.09f);
					made.normals.push_back(n[k]);
				}
				made.uvs.insert(made.uvs.end(), { a, b });
				made.mirroredUvs.insert(made.mirroredUvs.end(), { 1.0f - a, b });
			}
			for (const std::uint32_t corner : { 0u, 1u, 2u, 0u, 2u, 3u }) made.indices.push_back(card * 4u + corner);
		}
		return made;
	}();
	return cards;
}

// A square picture whose right half passes: by its alpha, or by its red with an alpha of 1 everywhere.
void WriteHalf(const fs::path& path, bool byRed = false, std::uint8_t blue = 40, bool leftHalf = false)
{
	std::vector<std::uint8_t> bytes{ 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, kTexels, 0, kTexels, 0, 32, 0x28 }; // TGA, first row on top
	for (int y = 0; y < kTexels; ++y) {
		for (int x = 0; x < kTexels; ++x) {
			const std::uint8_t passes = (x >= kTexels / 2) != leftHalf ? 255 : 0;
			bytes.insert(bytes.end(), { blue, 200, byRed ? passes : std::uint8_t{ 90 }, byRed ? std::uint8_t{ 255 } : passes });
		}
	}
	std::ofstream(path, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

struct Cells
{
	std::uint32_t all = 0, hidden = 0;
	double cover = 0.0;
};

// The voxel cells in an entry's own pages, and those whose texture coordinate is not between the bounds in u.
Cells ReadCells(const std::vector<org::clod::ClusterLODGroupDiskLocator>& pages, const org::clod::ClusterLODCacheSource& source, float from, float to)
{
	std::ifstream in(fs::path(org::clod::CLodCache::ResolveContainerPath(source)), std::ios::binary);
	Cells cells;
	for (const auto& locator : pages) {
		std::vector<std::byte> bytes(locator.blobSizeBytes);
		in.seekg(static_cast<std::streamoff>(locator.blobOffset));
		if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("a page cannot be read");
		org::clod::CLodCache::VoxelPage page;
		if (org::clod::CLodCache::GetPageKind(bytes) != org::clod::CLodCache::PageKind::Voxel || !org::clod::CLodCache::VoxelPage::Parse(bytes, page)) continue;
		for (std::uint32_t c = 0; c < page.ClusterCount(); ++c) {
			const auto cluster = page.Cluster(c);
			const double area = static_cast<double>(cluster.aabbMinAndVoxelWidth.w) * cluster.aabbMinAndVoxelWidth.w;
			for (std::uint32_t k = 0; k < cluster.cubeCount; ++k) {
				const auto cube = page.Cube(cluster.firstCube + k);
				for (std::uint32_t a = 0; a < static_cast<std::uint32_t>(std::popcount(cube.occupancyMask)); ++a) {
					const auto cell = page.Attribute(cube.firstAttribute + a);
					++cells.all;
					cells.hidden += cell.uv.x < from - 0.01f || cell.uv.x > to + 0.01f ? 1u : 0u;
					cells.cover += cell.opacity * area;
				}
			}
		}
	}
	return cells;
}

int Expect(const char* what, const Cells& cells, bool cutOut)
{
	std::printf("%s: %u cells, %u on transparent texels, cover %.3f\n", what, cells.all, cells.hidden, cells.cover);
	if (!rev::Control(cells.all > 100u, "the mesh has voxels")) return rev::kBroken;
	if (cutOut && cells.hidden != 0u) {
		std::printf("BUG asset-12: %s: expected no cell on a transparent texel\n", what);
		return rev::kBug;
	}
	return cutOut || rev::Control(cells.hidden * 4u > cells.all, "without a cut-out the cells are all over the texture") ? rev::kPass : rev::kBroken;
}

// ---- USD

std::string List(const std::vector<float>& values, std::size_t width, bool flipV = false)
{
	std::string text;
	for (std::size_t i = 0; i < values.size(); i += width) {
		text += i ? ", (" : "(";
		for (std::size_t k = 0; k < width; ++k) text += (k ? ", " : "") + std::to_string(flipV && k == 1u ? 1.0f - values[i + k] : values[i + k]);
		text += ")";
	}
	return text;
}

std::string UsdMesh(const std::string& name, const std::string& material)
{
	const Cards& cards = Bush();
	std::string counts, indices;
	for (std::size_t i = 0; i < cards.indices.size(); ++i) {
		indices += (i ? ", " : "") + std::to_string(cards.indices[i]);
		if (i % 3u == 0u) counts += i ? ", 3" : "3";
	}
	return "def Mesh \"" + name + "\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n    uniform bool doubleSided = 1\n"
		"    uniform token subdivisionScheme = \"none\"\n    int[] faceVertexCounts = [" + counts + "]\n    int[] faceVertexIndices = [" + indices + "]\n"
		"    point3f[] points = [" + List(cards.positions, 3u) + "]\n    normal3f[] normals = [" + List(cards.normals, 3u) + "] (\n        interpolation = \"vertex\"\n    )\n"
		"    texCoord2f[] primvars:st = [" + List(cards.uvs, 2u, true) + "] (\n        interpolation = \"vertex\"\n    )\n"
		"    texCoord2f[] primvars:st1 = [" + List(cards.mirroredUvs, 2u, true) + "] (\n        interpolation = \"vertex\"\n    )\n"
		"    rel material:binding = </Root/" + material + ">\n}\n";
}

struct UsdMaterial
{
	std::string file;
	const char* output = "a";
	bool tested = true;
	const char* set = "st";
	const char* transform = ""; // of a UsdTransform2d
	const char* texture = "";   // further inputs of the UsdUVTexture
	bool ownColour = false;     // the colour is a texture of its own at st: a mesh keeps the sets that its material reads
};

std::string UsdText(const std::string& name, const UsdMaterial& material)
{
	const std::string path = "/Root/" + name;
	const bool moved = *material.transform != 0;
	const auto reader = [](const char* node, const char* set) {
		return std::string("    def Shader \"") + node + "\"\n    {\n        uniform token info:id = \"UsdPrimvarReader_float2\"\n        string inputs:varname = \"" + set +
			"\"\n        float2 outputs:result\n    }\n";
	};
	return "def Material \"" + name + "\"\n{\n    token outputs:surface.connect = <" + path + "/S.outputs:surface>\n"
		"    def Shader \"S\"\n    {\n        uniform token info:id = \"UsdPreviewSurface\"\n        color3f inputs:diffuseColor.connect = <" + path + (material.ownColour ? "/C" : "/T") + ".outputs:rgb>\n" +
		(material.tested ? "        float inputs:opacity.connect = <" + path + "/T.outputs:" + material.output + ">\n        float inputs:opacityThreshold = 0.5\n" : std::string()) +
		"        token outputs:surface\n    }\n    def Shader \"T\"\n    {\n        uniform token info:id = \"UsdUVTexture\"\n        asset inputs:file = @" + material.file +
		"@\n        float2 inputs:st.connect = <" + path + (moved ? "/X" : "/R") + ".outputs:result>\n        " + material.texture +
		"\n        float3 outputs:rgb\n        float outputs:r\n        float outputs:a\n    }\n" +
		(moved ? "    def Shader \"X\"\n    {\n        uniform token info:id = \"UsdTransform2d\"\n        float2 inputs:in.connect = <" + path + "/R.outputs:result>\n        " +
			material.transform + "\n        float2 outputs:result\n    }\n" : std::string()) +
		reader("R", material.set) + (material.ownColour ? reader("Q", "st") + "    def Shader \"C\"\n    {\n        uniform token info:id = \"UsdUVTexture\"\n        asset inputs:file = @" +
			material.file + "@\n        float2 inputs:st.connect = <" + path + "/Q.outputs:result>\n        float3 outputs:rgb\n    }\n" : std::string()) + "}\n";
}

std::string UsdModel(const std::string& body) { return std::string(asset::kUsdHeader) + "def Xform \"Root\"\n{\n" + body + "}\n"; }

std::shared_ptr<Mesh> ImportUsd(const fs::path& folder, const std::string& name, const std::string& text, bool assembly)
{
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false;
	USDLoader::InMemoryStageOptions options;
	options.sourceIdentifier = options.layerIdentifierHint = (folder / (name + ".usda")).generic_string();
	options.allowWholeAssetAssembly = options.requireWholeAssetAssembly = assembly;
	const auto payload = USDLoader::LoadImportedAssetFromUsdBytes(text, options, settings);
	return payload && payload->meshes.size() == 1u ? payload->meshes[0] : nullptr;
}

int CheckUsd(const fs::path& root)
{
	const std::string alpha = (root / "half.tga").generic_string(), red = (root / "red.tga").generic_string();
	struct Form
	{
		const char* what;
		UsdMaterial material;
		float from, to; // the u that shows
	};
	for (const Form& form : {
		Form{ "opaque", { .file = alpha, .tested = false }, 0.0f, 0.0f },
		Form{ "alpha", { .file = alpha }, 0.5f, 1.0f },
		Form{ "red", { .file = red, .output = "r" }, 0.5f, 1.0f },
		Form{ "second_set", { .file = alpha, .set = "st1", .ownColour = true }, 0.0f, 0.5f },
		Form{ "second_set_alone", { .file = alpha, .set = "st1" }, 0.5f, 1.0f }, // the one UV of a voxel is of the set the material reads
		Form{ "moved", { .file = alpha, .transform = "float2 inputs:translation = (0.5, 0)", .texture = "token inputs:wrapS = \"repeat\"" }, 0.0f, 0.5f },
		Form{ "turned", { .file = alpha, .transform = "float inputs:rotation = 180\n        float2 inputs:translation = (1, 1)" }, 0.0f, 0.5f },
		Form{ "mirrored", { .file = alpha, .transform = "float2 inputs:scale = (2, 1)", .texture = "token inputs:wrapS = \"mirror\"" }, 0.25f, 0.75f },
		Form{ "black", { .file = alpha, .transform = "float2 inputs:scale = (2, 1)\n        float2 inputs:translation = (-0.5, 0)", .texture = "token inputs:wrapS = \"black\"\n        float4 inputs:fallback = (0, 0, 0, 0)" }, 0.5f, 0.75f },
		Form{ "clamped", { .file = alpha, .transform = "float2 inputs:scale = (2, 1)\n        float2 inputs:translation = (-0.5, 0)", .texture = "token inputs:wrapS = \"clamp\"" }, 0.5f, 1.0f },
	}) {
		const bool cutOut = form.to > 0.0f;
		const auto mesh = ImportUsd(root, std::string("usd_") + form.what, UsdModel(UsdText("M", form.material) + UsdMesh("Bush", "M")), false);
		if (!rev::Control(mesh != nullptr, "the USD mesh is imported")) return rev::kBroken;
		const Cells cells = ReadCells(mesh->GetCLodAsset()->PageDiskLocators(), mesh->GetCLodCacheSource(), cutOut ? form.from : 0.5f, cutOut ? form.to : 1.0f);
		if (const int result = Expect((std::string("USD ") + form.what).c_str(), cells, cutOut)) return result;
	}
	return rev::kPass;
}

// Merged nodes of a USD assembly, and which placements of one mesh share its part.
int CheckAssembly(const fs::path& root)
{
	const auto placed = [&](const std::string& name, const std::vector<UsdMaterial>& materials) {
		std::string body, prototypes, list, indices, positions;
		for (std::size_t m = 0; m < materials.size(); ++m) {
			body += UsdText("M" + std::to_string(m), materials[m]);
			prototypes += "def Xform \"P" + std::to_string(m) + "\"\n{\n" + UsdMesh("Bush", "M" + std::to_string(m)) + "}\n";
			list += (m ? ", </Root/Field/P" : "</Root/Field/P") + std::to_string(m) + ">";
		}
		for (int i = 0; i < 12; ++i) {
			indices += (i ? ", " : "") + std::to_string(i % static_cast<int>(materials.size()));
			positions += (i ? ", (" : "(") + std::to_string(1.6 * (i % 4)) + ", " + std::to_string(1.6 * (i / 4)) + ", 0)";
		}
		return ImportUsd(root, name, UsdModel(body + "def PointInstancer \"Field\"\n{\n    rel prototypes = [" + list + "]\n    int[] protoIndices = [" + indices +
			"]\n    point3f[] positions = [" + positions + "]\n" + prototypes + "}\n"), true);
	};
	const UsdMaterial right{ .file = (root / "half.tga").generic_string() }, left{ .file = (root / "left.tga").generic_string() };
	UsdMaterial opaque = right, opaqueToo = left;
	opaque.tested = opaqueToo.tested = false;
	const auto whole = placed("placed_opaque", { opaque }), cut = placed("placed_cut_out", { right });
	if (!rev::Control(whole && cut, "the USD assemblies are imported")) return rev::kBroken;
	const Cells wholeCells = ReadCells(whole->GetCLodAsset()->PageDiskLocators(), whole->GetCLodCacheSource(), 0.5f, 1.0f);
	const Cells cutCells = ReadCells(cut->GetCLodAsset()->PageDiskLocators(), cut->GetCLodCacheSource(), 0.5f, 1.0f);
	if (const int result = Expect("merged opaque", wholeCells, false)) return result;
	if (const int result = Expect("merged cut-out", cutCells, true)) return result;

	const auto parts = [](const std::shared_ptr<Mesh>& mesh) {
		std::set<std::string> names;
		for (const auto& part : mesh->GetCLodAsset()->ExternalParts()) names.insert(part.sourceIdentifier + "|" + part.primPath + "|" + part.subsetName);
		return names;
	};
	const auto twoCuts = placed("placed_two_cut_outs", { right, left }), twoOpaque = placed("placed_two_opaque", { opaque, opaqueToo });
	if (!rev::Control(twoCuts && twoOpaque, "the assemblies of two materials are imported")) return rev::kBroken;
	std::printf("parts: %zu of one mesh with two cut-outs, %zu with two opaque materials\n", parts(twoCuts).size(), parts(twoOpaque).size());
	if (parts(twoOpaque).size() != 1u || parts(twoOpaque) != parts(whole)) {
		std::printf("BUG asset-12: opaque materials keep placements of one mesh apart\n");
		return rev::kBug;
	}
	if (parts(twoCuts).size() != 2u || !std::ranges::includes(parts(twoCuts), parts(cut))) {
		std::printf("BUG asset-12: expected a part for each cut-out of the mesh\n");
		return rev::kBug;
	}
	return rev::kPass;
}

// An edited picture makes a new entry only when it cuts out something else.
int CheckEdits(const fs::path& root)
{
	const fs::path file = root / "edited.tga";
	const auto entry = [&](const char* folder) {
		const auto mesh = ImportUsd(root, std::string("edited_") + folder, UsdModel(UsdText("M", { .file = file.generic_string() }) + UsdMesh("Bush", "M")), true);
		if (!mesh) throw std::runtime_error("the edited asset is not imported");
		const auto& source = mesh->GetCLodCacheSource();
		return source.sourceIdentifier.substr(source.sourceIdentifier.find(".usda")) + "|" + source.primPath;
	};
	WriteHalf(file);
	const std::string first = entry("same");
	WriteHalf(file, false, 77);
	fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(2));
	const std::string recoloured = entry("same");
	WriteHalf(file, false, 77, true);
	fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(4));
	const std::string moved = entry("same");
	std::printf("first      %s\nrecoloured %s\nmoved      %s\n", first.c_str(), recoloured.c_str(), moved.c_str());
	if (first != recoloured || first == moved) {
		std::printf("BUG asset-12: an entry's name follows what its material cuts out, and nothing else of the picture\n");
		return rev::kBug;
	}
	return rev::kPass;
}

// ---- glTF

int CheckGltf(const fs::path& root)
{
	const Cards& cards = Bush();
	{
		std::ofstream out(root / "bush.bin", std::ios::binary | std::ios::trunc);
		const auto write = [&](const auto& values) { out.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(values.size() * sizeof(values[0]))); };
		write(cards.positions); write(cards.normals); write(cards.uvs); write(cards.mirroredUvs); write(cards.indices);
	}
	const std::size_t vertices = kCards * 4u, indices = kCards * 6u;
	const auto extract = [&](const std::string& name, const std::string& mode, const std::string& factor, const std::string& reference, const std::string& sampler) {
		const auto number = [](std::size_t value) { return std::to_string(value); };
		std::string views, accessors;
		std::size_t offset = 0;
		const auto add = [&](std::size_t bytes, std::size_t count, const char* component, const char* type, const char* bounds) {
			views += (offset ? "," : "") + ("{\"buffer\":0,\"byteOffset\":" + number(offset)) + ",\"byteLength\":" + number(bytes) + "}";
			accessors += (offset ? "," : "") + ("{\"bufferView\":" + number(std::ranges::count(views, '{') - 1)) + ",\"componentType\":" + component + ",\"count\":" + number(count) +
				",\"type\":\"" + type + "\"" + bounds + "}";
			offset += bytes;
		};
		add(vertices * 12u, vertices, "5126", "VEC3", ",\"min\":[-0.6,-0.6,-0.6],\"max\":[0.6,0.6,0.6]");
		add(vertices * 12u, vertices, "5126", "VEC3", "");
		add(vertices * 8u, vertices, "5126", "VEC2", "");
		add(vertices * 8u, vertices, "5126", "VEC2", "");
		add(indices * 4u, indices, "5125", "SCALAR", "");
		std::ofstream(root / (name + ".gltf"), std::ios::trunc) << "{\"asset\":{\"version\":\"2.0\"},\"extensionsUsed\":[\"KHR_texture_transform\"],\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
			"\"nodes\":[{\"mesh\":0}],\"buffers\":[{\"uri\":\"bush.bin\",\"byteLength\":" << offset << "}],\"bufferViews\":[" << views << "],\"accessors\":[" << accessors << "],"
			"\"images\":[{\"uri\":\"half.tga\"}],\"samplers\":[" << sampler << "],\"textures\":[{\"source\":0,\"sampler\":0}],"
			"\"materials\":[{\"alphaMode\":\"" << mode << "\",\"doubleSided\":true,\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,1,1," << factor << "],\"baseColorTexture\":{\"index\":0" << reference << "}}}],"
			"\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2,\"TEXCOORD_1\":3},\"indices\":4,\"material\":0}]}]}";
		auto result = GlTFGeometryExtractor::ExtractAll((root / (name + ".gltf")).string());
		if (result.primitives.size() != 1u || !result.primitives[0].result.prebuiltData) throw std::runtime_error("the glTF mesh is not extracted");
		return std::move(*result.primitives[0].result.prebuiltData);
	};
	struct Form
	{
		const char* what;
		const char* mode;
		const char* factor;
		const char* reference;
		const char* sampler;
		float from, to;
	};
	for (const Form& form : {
		Form{ "opaque", "OPAQUE", "1", "", "{}", 0.0f, 0.0f },
		Form{ "alpha", "MASK", "1", "", "{}", 0.5f, 1.0f },
		Form{ "factor", "MASK", "0.6", "", "{}", 0.5f, 1.0f },
		Form{ "second_set", "MASK", "1", ",\"texCoord\":1", "{}", 0.5f, 1.0f },
		Form{ "moved", "MASK", "1", ",\"extensions\":{\"KHR_texture_transform\":{\"offset\":[0.5,0]}}", "{}", 0.0f, 0.5f },
		Form{ "mirrored", "MASK", "1", ",\"extensions\":{\"KHR_texture_transform\":{\"scale\":[2,1]}}", "{\"wrapS\":33648}", 0.25f, 0.75f },
		Form{ "clamped", "MASK", "1", ",\"extensions\":{\"KHR_texture_transform\":{\"scale\":[2,1],\"offset\":[-0.5,0]}}", "{\"wrapS\":33071}", 0.5f, 1.0f },
	}) {
		const bool cutOut = form.to > 0.0f;
		const auto data = extract(std::string("gltf_") + form.what, form.mode, form.factor, form.reference, form.sampler);
		const Cells cells = ReadCells(data.pageDiskLocators, data.cacheSource, cutOut ? form.from : 0.5f, cutOut ? form.to : 1.0f);
		if (const int result = Expect((std::string("glTF ") + form.what).c_str(), cells, cutOut)) return result;
	}
	return rev::kPass;
}

int Run(const fs::path& root)
{
	{
		std::string assets;
		for (const char* name : { "usd_opaque.usda", "usd_alpha.usda", "usd_red.usda", "usd_second_set.usda", "usd_second_set_alone.usda", "usd_moved.usda", "usd_turned.usda", "usd_mirrored.usda",
				"usd_black.usda", "usd_clamped.usda", "placed_opaque.usda", "placed_cut_out.usda", "placed_two_cut_outs.usda", "placed_two_opaque.usda", "edited_same.usda",
				"gltf_opaque.gltf", "gltf_alpha.gltf", "gltf_factor.gltf", "gltf_second_set.gltf", "gltf_moved.gltf", "gltf_mirrored.gltf", "gltf_clamped.gltf" }) {
			assets += (assets.empty() ? "\"" : ",\"") + std::string(name) + "\":{\"clod\":{\"coveragePreservationMode\":\"voxel\"}}";
		}
		std::ofstream(root / "settings.json") << "{\"assets\":{" << assets << "}}";
		_putenv_s("SARP_ASSET_SETTINGS_CONFIG", (root / "settings.json").string().c_str()); // before anything asks for a mesh's settings
	}
	WriteHalf(root / "half.tga");
	WriteHalf(root / "left.tga", false, 40, true);
	WriteHalf(root / "red.tga", true);
	for (int (*check)(const fs::path&) : { &CheckUsd, &CheckAssembly, &CheckEdits, &CheckGltf }) {
		if (const int result = check(root)) return result;
	}
	return rev::kPass;
}
}

int main()
{
	return rev::Main("asset_cut_out_voxels", Run);
}
