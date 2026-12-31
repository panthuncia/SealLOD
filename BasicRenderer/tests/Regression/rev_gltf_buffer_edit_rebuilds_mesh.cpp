// A glTF exported again with other vertices imports with its new geometry, also when nothing in its JSON and no buffer's size changed
// (vertices moved inside the bounds, new normals, UVs, colours or weights). The same for a .glb, whose buffer is its own binary chunk.
// An unchanged buffer is not read for its identity again.

#include "rev_test_support.h"

#include <BasicRenderer/Assets/Import/GlTFGeometryExtractor.h>

#include <chrono>

namespace {
namespace fs = std::filesystem;

// The radius of the only mesh's bounding sphere; < 0 on failure.
float ImportRadius(const fs::path& path)
{
	const auto result = GlTFGeometryExtractor::ExtractAll(path.string());
	if (result.primitives.size() != 1u || !result.primitives[0].result.prebuiltData) return -1.0f;
	return result.primitives[0].result.prebuiltData->objectBoundingSphere.sphere.w;
}

std::string Identity(const fs::path& path) { return GlTFGeometryExtractor::ExtractAll(path.string()).sourceIdentifier; }

// The lines of the record of buffer hashes: one for each buffer hashed.
std::size_t HashedBuffers(const fs::path& root)
{
	std::ifstream in(root / "cache" / "gltf" / "buffer_hashes.tsv", std::ios::binary);
	std::size_t lines = 0;
	for (std::string line; std::getline(in, line);) ++lines;
	return lines;
}

// Writes a file again with a later time. Two writes within one tick of the system clock (up to 16 ms) have the same time, and the
// record goes by size and time.
void Edit(const fs::path& path, void (*write)(const fs::path&, bool), bool disc)
{
	const auto before = fs::last_write_time(path);
	write(path, disc);
	fs::last_write_time(path, before + std::chrono::seconds(1));
}

int Run(const fs::path& root)
{
	// A square and a disc with the same bounding box: radii of about 1.41 and 1.
	rev::WriteGridGltf(root / "edited.gltf", "edited.bin", "[1,1,1,1]");
	rev::WriteGridGltf(root / "fresh.gltf", "fresh.bin", "[1,1,1,1]");
	rev::WriteGridBuffer(root / "edited.bin", false);
	rev::WriteGridBuffer(root / "fresh.bin", true);
	const float square = ImportRadius(root / "edited.gltf");
	const float disc = ImportRadius(root / "fresh.gltf");
	std::printf("radii: square %g, disc %g\n", square, disc);
	if (!rev::Control(square > 0.0f && disc > 0.0f && disc < 0.9f * square, "the two shapes import with their own bounds")) return rev::kBroken;
	const std::string squareIdentity = Identity(root / "edited.gltf");
	const std::size_t hashed = HashedBuffers(root);
	if (hashed != 2u || Identity(root / "edited.gltf") != squareIdentity || HashedBuffers(root) != hashed) {
		std::printf("BUG rev-2: expected each unchanged buffer hashed once, got %zu then %zu records for 2 buffers\n", hashed, HashedBuffers(root));
		return rev::kBug;
	}

	Edit(root / "edited.bin", &rev::WriteGridBuffer, true);
	const float after = ImportRadius(root / "edited.gltf");
	if (!(after > 0.0f && after < 0.5f * (square + disc))) {
		std::printf("BUG rev-2: expected the changed buffer's radius %g, got %g (the earlier version's was %g)\n", disc, after, square);
		return rev::kBug;
	}
	Edit(root / "edited.bin", &rev::WriteGridBuffer, false);
	if (const auto restored = Identity(root / "edited.gltf"); restored != squareIdentity) {
		std::printf("BUG rev-2: the first content again: expected its identity %s, got %s\n", squareIdentity.c_str(), restored.c_str());
		return rev::kBug;
	}

	rev::WriteGridGlb(root / "edited.glb", false);
	const float glbSquare = ImportRadius(root / "edited.glb");
	if (!rev::Control(std::fabs(glbSquare - square) < 1e-3f, "the .glb imports as the .gltf")) return rev::kBroken;
	Edit(root / "edited.glb", &rev::WriteGridGlb, true);
	const float glbAfter = ImportRadius(root / "edited.glb");
	if (!(glbAfter > 0.0f && glbAfter < 0.5f * (square + disc))) {
		std::printf("BUG rev-2: .glb: expected the changed chunk's radius %g, got %g\n", disc, glbAfter);
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main() { return rev::Main("rev_gltf_buffer", Run); }
