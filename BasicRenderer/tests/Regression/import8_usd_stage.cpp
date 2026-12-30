// USD composition the importer must follow: point instancers, scenegraph instances, variants, partial material subsets, meshes without
// points. One case per finding (the argument). CPU only. The expected values follow from the OpenUSD schemas; each case names its rule.

#include "asset_usd_support.h"

#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include <BasicRenderer/Assets/Import/USDGeometryExtractor.h>

#include <Windows.h>

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;

pxr::UsdStageRefPtr Stage(const std::string& body)
{
	const pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
	if (!stage || !stage->GetRootLayer()->ImportFromString(asset::kUsdHeader + body)) throw std::runtime_error("the stage does not parse");
	return stage;
}

// Where the assembly places each mesh of a stage, sorted.
std::vector<double> Placements(const std::string& body)
{
	std::vector<double> x;
	for (const auto& instance : USDGeometryExtractor::EnumerateAssemblyMeshInstances(Stage(body), pxr::UsdTimeCode::Default()))
		x.push_back(instance.localToStage.ExtractTranslation()[0]);
	std::ranges::sort(x);
	return x;
}

std::string Mesh(const std::string& name) { return "def Mesh \"" + name + "\"\n{\n" + asset::GridAttributes() + "}\n"; }

std::string Translate(int x)
{
	return "    double3 xformOp:translate = (" + std::to_string(x) + ", 0, 0)\n    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n";
}

// One element at x = 1 in the instancer's space.
std::string Instancer(int offset, const char* visibility)
{
	return "def Xform \"Root\"\n{\ndef PointInstancer \"Instancer\"\n{\n" + Translate(offset) +
		"    token visibility = \"" + visibility + "\"\n    rel prototypes = </Root/Instancer/Prototypes/Quad>\n"
		"    int[] protoIndices = [0]\n    point3f[] positions = [(1, 0, 0)]\n"
		"def Scope \"Prototypes\"\n{\n" + Mesh("Quad") + "}\n}\n}\n";
}

// UsdGeomPointInstancer: the instance transforms are in the instancer's own space, below its local-to-world transform.
int InstancerPlacement()
{
	const auto origin = Placements(Instancer(0, "inherited"));
	if (!rev::Control(origin.size() == 1u && std::fabs(origin[0] - 1.0) < 1e-6, "an instancer at the origin places its element at x = 1"))
		return rev::kBroken;
	const auto moved = Placements(Instancer(10, "inherited"));
	if (moved.size() != 1u || std::fabs(moved[0] - 11.0) > 1e-6) {
		std::printf("BUG import-F1: expected the element of an instancer at x = 10 at x = 11, got %g (%zu elements)\n",
			moved.empty() ? NAN : moved[0], moved.size());
		return rev::kBug;
	}
	return rev::kPass;
}

// UsdGeomImageable: an invisible prim hides everything below it, which for an instancer is its instances.
// The prototypes are outside the instancer here: below it they would be invisible themselves.
int InstancerVisibility()
{
	const auto scene = [](const char* visibility) {
		return std::string("def Xform \"Root\"\n{\ndef PointInstancer \"Instancer\"\n{\n    token visibility = \"") + visibility +
			"\"\n    rel prototypes = </Root/Library/Quad>\n    int[] protoIndices = [0]\n    point3f[] positions = [(1, 0, 0)]\n}\n"
			"def Scope \"Library\"\n{\n" + Mesh("Quad") + "}\n}\n";
	};
	if (!rev::Control(Placements(scene("inherited")).size() == 1u, "a visible instancer has its one element")) return rev::kBroken;
	const auto hidden = Placements(scene("invisible"));
	if (!hidden.empty()) {
		std::printf("BUG import-F6: expected nothing from an invisible instancer, got %zu element(s)\n", hidden.size());
		return rev::kBug;
	}
	return rev::kPass;
}

// Scenegraph instancing shares prims between instances and does not change what is drawn.
int ScenegraphInstances()
{
	const auto scene = [](const char* second) {
		return "class Xform \"Asset\"\n{\n" + Mesh("Quad") + "}\ndef Xform \"Root\"\n{\n"
			"def Xform \"A\" (\n    prepend references = </Asset>\n)\n{\n" + Translate(1) + "}\n"
			"def Xform \"B\" (\n    " + second + "prepend references = </Asset>\n)\n{\n" + Translate(2) + "}\n}\n";
	};
	if (!rev::Control(Placements(scene("")).size() == 2u, "two ordinary references give two meshes")) return rev::kBroken;
	const auto mixed = Placements(scene("instanceable = true\n    "));
	if (mixed.size() != 2u) {
		std::printf("BUG import-F4: expected 2 meshes when one of two references is instanceable, got %zu\n", mixed.size());
		return rev::kBug;
	}
	return rev::kPass;
}

// Two references of one mesh prim with different variants of that prim have different points, so they need different cache entries.
int MeshVariant(const fs::path& root)
{
	const fs::path file = root / "variants.usda";
	{
		const std::string smallGrid = asset::GridAttributes();
		const std::string text = rev::UsdGrid(10.0f);
		const std::size_t begin = text.find("{\n") + 2u;
		const std::string large = text.substr(begin, text.rfind('}') - begin);
		const auto shape = [](const char* name, const char* variant) {
			return std::string("def Mesh \"") + name + "\" (\n    prepend references = </Shape>\n    variants = { string size = \"" + variant + "\" }\n)\n{\n}\n";
		};
		std::ofstream(file) << asset::kUsdHeader << "class Mesh \"Shape\" (\n    prepend variantSets = \"size\"\n)\n{\nvariantSet \"size\" = {\n\"small\" {\n"
			<< smallGrid << "}\n\"large\" {\n" << large << "}\n}\n}\nclass Mesh \"Other\"\n{\n" << smallGrid << "}\ndef Xform \"Root\"\n{\n"
			<< shape("Small", "small") << shape("Large", "large") << "def Mesh \"Plain\" (\n    prepend references = </Other>\n)\n{\n}\n"
			<< "def Mesh \"Flipped\" (\n    prepend references = </Other>\n)\n{\n    uniform token orientation = \"leftHanded\"\n}\n}\n";
	}
	const pxr::UsdStageRefPtr stage = pxr::UsdStage::Open(file.generic_string());
	if (!stage) return rev::Control(false, "the stage opens"), rev::kBroken;
	const auto mesh = [&](const char* name) { return pxr::UsdGeomMesh(stage->GetPrimAtPath(pxr::SdfPath(std::string("/Root/") + name))); };
	const auto width = [&](const char* name) {
		pxr::VtArray<pxr::GfVec3f> points;
		if (!mesh(name) || !mesh(name).GetPointsAttr().Get(&points)) return 0.0f;
		float most = 0.0f;
		for (const auto& point : points) most = (std::max)(most, point[0]);
		return most;
	};
	if (!rev::Control(std::fabs(width("Small") - 1.0f) < 1e-4f && std::fabs(width("Large") - 10.0f) < 1e-4f, "the variants are 1 and 10 wide"))
		return rev::kBroken;
	const auto identity = [&](const char* name) {
		const auto value = org::clod::CLodCacheLoader::BuildIdentity(mesh(name), stage, "");
		return value.sourceIdentifier + "|" + value.primPath + "|" + value.subsetName;
	};
	if (!rev::Control(identity("Small") != identity("Plain"), "references of two different meshes have different identities")) return rev::kBroken;
	if (identity("Plain") == identity("Flipped")) {
		std::printf("BUG import-F10: expected a reference with its own winding to have its own cache identity, got: %s\n", identity("Flipped").c_str());
		return rev::kBug;
	}
	if (identity("Small") == identity("Large")) {
		std::printf("BUG import-F10: expected two variants of a mesh to have two cache identities, got one: %s\n", identity("Large").c_str());
		return rev::kBug;
	}
	return rev::kPass;
}

std::size_t Triangles(const std::string& name, const std::string& body)
{
	std::size_t count = 0;
	const auto payload = asset::Import(name, asset::kUsdHeader + body);
	if (!payload) return 0;
	for (const auto& part : payload->parts) {
		for (const auto& geometry : part.prototypeGeometries) count += geometry.indices.size() / 3u;
	}
	return count;
}

// UsdGeomSubset, UsdShadeMaterialBindingAPI: faces in no materialBind subset keep the mesh's own material; they are still drawn.
int UncoveredFaces()
{
	const auto scene = [](const std::string& subset) {
		return "def Xform \"Root\"\n{\ndef Material \"Red\"\n{\n    token outputs:surface.connect = </Root/Red/Surface.outputs:surface>\n"
			"def Shader \"Surface\"\n{\n    uniform token info:id = \"UsdPreviewSurface\"\n    token outputs:surface\n}\n}\n"
			"def Mesh \"Quad\"\n{\n" + asset::GridAttributes() + subset + "}\n}\n";
	};
	const auto faces = [](int count) {
		std::string text = "def GeomSubset \"Part\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n    uniform token elementType = \"face\"\n"
			"    uniform token familyName = \"materialBind\"\n    int[] indices = [";
		for (int i = 0; i < count; ++i) text += (i ? ", " : "") + std::to_string(i);
		return text + "]\n    rel material:binding = </Root/Red>\n}\n";
	};
	if (!rev::Control(Triangles("import_subset_none.usda", scene("")) == 32u && Triangles("import_subset_all.usda", scene(faces(16))) == 32u,
			"the mesh has 32 triangles without a subset and with one that covers it")) return rev::kBroken;
	const std::size_t half = Triangles("import_subset_half.usda", scene(faces(8)));
	if (half != 32u) {
		std::printf("BUG import-F9: expected 32 triangles when a subset covers half of the mesh, got %zu\n", half);
		return rev::kBug;
	}
	return rev::kPass;
}

// Parts of an assembly are named by their content, and one worker builds a content while it holds that name's lock. While its build
// waits for its own parallel work, the worker must not take up another mesh of the import: with the same content it needs the same lock.
// Several contents at once, or every other worker waits for the one lock and none takes a share of its holder's work.
int SameContent()
{
	constexpr int kSide = 128; // several groups at each level of detail, so that a build has parallel work
	constexpr int kContents = 8, kCopies = 16, kRounds = 4;
	std::string counts, indices;
	for (int y = 0; y < kSide; ++y) {
		for (int x = 0; x < kSide; ++x) {
			const int a = y * (kSide + 1) + x;
			counts += counts.empty() ? "4" : ", 4";
			for (const int index : { a, a + kSide + 1, a + kSide + 2, a + 1 }) indices += (indices.empty() ? "" : ", ") + std::to_string(index);
		}
	}
	USDGeometryExtractor::ExtractOptions options;
	options.nameByContent = true;
	for (int round = 0; round < kRounds; ++round) {
		std::string text;
		for (int content = 0; content < kContents; ++content) {
			std::string points;
			const double scale = 1.0 + 0.1 * content + 0.01 * round;
			for (int y = 0; y <= kSide; ++y) {
				for (int x = 0; x <= kSide; ++x) {
					points += (points.empty() ? "(" : ", (") + std::to_string(x * 0.1) + ", " + std::to_string(std::sin(x * 0.7) * std::cos(y * 0.9) * scale) + ", " + std::to_string(y * 0.1) + ")";
				}
			}
			text += "class Mesh \"Content" + std::to_string(content) + "\"\n{\n    uniform token subdivisionScheme = \"none\"\n    int[] faceVertexCounts = [" + counts +
				"]\n    int[] faceVertexIndices = [" + indices + "]\n    point3f[] points = [" + points + "]\n}\n";
		}
		text += "def Xform \"Root\"\n{\n";
		for (int i = 0; i < kContents * kCopies; ++i) {
			text += "def Mesh \"Mesh" + std::to_string(i) + "\" (\n    prepend references = </Content" + std::to_string(i % kContents) + ">\n)\n{\n}\n";
		}
		std::string problem;
		std::size_t meshes = 0;
		try {
			const auto result = USDGeometryExtractor::ExtractAllFromStage(Stage(text + "}\n"), "import_same_content.usda", 1u, options);
			for (const auto& mesh : result.submeshes) meshes += mesh.prebuiltData && !mesh.prebuiltData->groups.empty() ? 1u : 0u;
		} catch (const std::exception& error) {
			problem = error.what();
		}
		if (!problem.empty() || meshes != static_cast<std::size_t>(kContents * kCopies)) {
			std::printf("BUG import-same-content: round %d: expected %d meshes of %d contents, got %zu: %s\n", round, kContents * kCopies, kContents, meshes, problem.c_str());
			return rev::kBug;
		}
	}
	return rev::kPass;
}

LONG WINAPI ReportDivision(EXCEPTION_POINTERS* info)
{
	const bool division = info->ExceptionRecord->ExceptionCode == EXCEPTION_INT_DIVIDE_BY_ZERO;
	std::printf(division ? "BUG import-F8: expected the mesh without points to be skipped, got an integer division by zero\n"
		: "CONTROL BROKEN: exception 0x%lx\n", info->ExceptionRecord->ExceptionCode);
	std::fflush(stdout);
	TerminateProcess(GetCurrentProcess(), division ? rev::kBug : rev::kBroken);
	return EXCEPTION_EXECUTE_HANDLER;
}

// A mesh with faces and no points has nothing to draw; the rest of the file does.
int NoPoints()
{
	std::string attributes = asset::GridAttributes();
	const std::size_t points = attributes.find("    point3f[] points");
	attributes.erase(points, attributes.find('\n', points) + 1u - points);
	if (!rev::Control(Triangles("import_points.usda", "def Xform \"Root\"\n{\n" + Mesh("Good") + "}\n") == 32u, "a mesh with points imports"))
		return rev::kBroken;
	std::fflush(stdout);
	SetUnhandledExceptionFilter(ReportDivision);
	const std::size_t rest = Triangles("import_no_points.usda", "def Xform \"Root\"\n{\n" + Mesh("Good") + "def Mesh \"Empty\"\n{\n" + attributes + "}\n}\n");
	if (rest != 32u) {
		std::printf("BUG import-F8: expected the 32 triangles of the other mesh, got %zu\n", rest);
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main(int argc, char** argv)
{
	const std::string name = argc > 1 ? argv[1] : "";
	return rev::Main(("import_usd_" + name).c_str(), [&](const fs::path& root) {
		if (name == "instancer_placement") return InstancerPlacement();
		if (name == "instancer_visibility") return InstancerVisibility();
		if (name == "scenegraph_instances") return ScenegraphInstances();
		if (name == "mesh_variant") return MeshVariant(root);
		if (name == "uncovered_faces") return UncoveredFaces();
		if (name == "no_points") return NoPoints();
		if (name == "same_content") return SameContent();
		std::printf("CONTROL BROKEN: no such case\n");
		return rev::kBroken;
	});
}
