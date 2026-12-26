// A USD mesh keeps the normals its file states, hard edges included. ORGCLOD_SMOOTH_SOURCE_NORMALS=1 averages them over the faces
// around each position instead, as a mesh without normals is always treated.

#include "asset_usd_support.h"

#include <cmath>
#include <cstdlib>

namespace {
namespace fs = std::filesystem;

// Two unit quads that meet at a right angle along z: one faces up (+y), one faces +x. The edge's points are shared.
std::string Fold(const std::string& normals)
{
	return std::string(asset::kUsdHeader) + "def Xform \"Root\"\n{\ndef Mesh \"Fold\"\n{\n"
		"    uniform token subdivisionScheme = \"none\"\n"
		"    int[] faceVertexCounts = [4, 4]\n    int[] faceVertexIndices = [0, 1, 2, 3, 3, 2, 4, 5]\n"
		"    point3f[] points = [(0, 1, 0), (0, 1, 1), (1, 1, 1), (1, 1, 0), (1, 0, 1), (1, 0, 0)]\n" + normals + "}\n}\n";
}

std::string FaceVarying(const char* first)
{
	return "    normal3f[] normals = [" + std::string(first) + ", (0, 1, 0), (0, 1, 0), (0, 1, 0), (3, 0, 0), (3, 0, 0), (3, 0, 0), (3, 0, 0)] (\n"
		"        interpolation = \"faceVarying\"\n    )\n";
}

struct Counts {
	int vertices = 0, flat = 0, tilted = 0, invalid = 0;
};

// flat: along +y or +x. tilted: any other unit normal.
Counts Import(const std::string& name, const std::string& normals)
{
	Counts counts;
	const auto payload = asset::Import(name, Fold(normals));
	if (!payload) return counts;
	for (const auto& part : payload->parts) {
		for (const auto& geometry : part.prototypeGeometries) {
			for (const auto& vertex : geometry.vertices) {
				const float x = vertex.normal.x, y = vertex.normal.y, z = vertex.normal.z;
				++counts.vertices;
				if (!(std::fabs(std::sqrt(x * x + y * y + z * z) - 1.0f) < 1e-3f)) ++counts.invalid;
				else ++(x > 0.999f || y > 0.999f ? counts.flat : counts.tilted);
			}
		}
	}
	return counts;
}

bool Expect(const char* what, const Counts& counts, int tilted)
{
	std::printf("%s: %d vertices, %d flat, %d tilted, %d invalid\n", what, counts.vertices, counts.flat, counts.tilted, counts.invalid);
	if (counts.vertices > 0 && counts.invalid == 0 && counts.tilted == tilted) return true;
	std::printf("BUG asset-2: %s: expected %d tilted and no invalid normals\n", what, tilted);
	return false;
}

int Run(const fs::path&)
{
	_putenv_s("ORGCLOD_SMOOTH_SOURCE_NORMALS", "");
	const Counts none = Import("asset_normals_none.usda", "");
	if (!rev::Control(none.vertices > 0 && none.tilted > 0 && none.invalid == 0, "a mesh without normals is smoothed over its edge")) return rev::kBroken;
	bool ok = Expect("authored", Import("asset_normals_authored.usda", FaceVarying("(0, 1, 0)")), 0);
	ok &= Expect("one without a direction", Import("asset_normals_zero.usda", FaceVarying("(0, 0, 0)")), 0); // corner 0 is only on the upper quad
	ok &= Expect("too few", Import("asset_normals_few.usda", "    normal3f[] normals = [(0, 1, 0)] (\n        interpolation = \"faceVarying\"\n    )\n"), none.tilted);
	_putenv_s("ORGCLOD_SMOOTH_SOURCE_NORMALS", "1");
	ok &= Expect("smoothing asked for", Import("asset_normals_smooth.usda", FaceVarying("(0, 1, 0)")), none.tilted);
	return ok ? rev::kPass : rev::kBug;
}
}

int main()
{
	return rev::Main("asset_usd_normals", Run);
}
