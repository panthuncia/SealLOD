// Review 2026-12-26, area clodbuild, finding usd-source-change: a USD file changed on disk imports with its new geometry, not with
// the cluster LOD an earlier version of the file left in the cache.
//
// Exit code: 0 pass, 1 the bug is there, 2 a control or the setup failed. CPU only. It links the renderer, because BasicRenderer's USD
// extractor forms the cache identity under test. The stale entry is found by its key, so a second process would find it too; one process
// is enough to show it.

#include <BasicRenderer/Assets/Import/USDGeometryExtractor.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>

#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace {
namespace fs = std::filesystem;

// A flat 4 x 4 quad grid of the given size, one mesh.
void WriteGrid(const fs::path& path, float size)
{
	constexpr int n = 4;
	std::ofstream out(path, std::ios::trunc);
	out << "#usda 1.0\n(\n    defaultPrim = \"Grid\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n\ndef Mesh \"Grid\"\n{\n"
		<< "    uniform token subdivisionScheme = \"none\"\n    int[] faceVertexCounts = [";
	for (int i = 0; i < n * n; ++i) out << (i ? ", 4" : "4");
	out << "]\n    int[] faceVertexIndices = [";
	for (int y = 0; y < n; ++y) {
		for (int x = 0; x < n; ++x) {
			const int a = y * (n + 1) + x;
			out << (x + y ? ", " : "") << a << ", " << a + 1 << ", " << a + n + 2 << ", " << a + n + 1;
		}
	}
	out << "]\n    point3f[] points = [";
	for (int y = 0; y <= n; ++y) {
		for (int x = 0; x <= n; ++x) out << (x + y ? ", " : "") << "(" << size * x / n << ", " << size * y / n << ", 0)";
	}
	out << "]\n    normal3f[] normals = [";
	for (int i = 0; i < (n + 1) * (n + 1); ++i) out << (i ? ", " : "") << "(0, 0, 1)";
	out << "] (\n        interpolation = \"vertex\"\n    )\n}\n";
}

// The radius of the imported mesh's bounding sphere, under the source identifier ModelLoader gives a USD file (its path); < 0 on failure.
float ImportRadius(const fs::path& path)
{
	const std::string file = path.generic_string();
	if (const pxr::SdfLayerHandle layer = pxr::SdfLayer::Find(file)) layer->Reload(true); // no older version kept by USD
	const pxr::UsdStageRefPtr stage = pxr::UsdStage::Open(file);
	if (!stage) return -1.0f;
	const USDGeometryExtractor::StageExtractionResult result = USDGeometryExtractor::ExtractAllFromStage(stage, file);
	if (result.submeshes.size() != 1u || !result.submeshes[0].prebuiltData) return -1.0f;
	return result.submeshes[0].prebuiltData->objectBoundingSphere.sphere.w;
}

int Run(const fs::path& root)
{
	// Half the diagonal: about 0.71 for size 1 and 7.07 for size 10.
	const fs::path edited = root / "edited.usda", fresh = root / "fresh.usda";
	WriteGrid(edited, 1.0f);
	WriteGrid(fresh, 10.0f);
	const float before = ImportRadius(edited);
	const float expected = ImportRadius(fresh);
	if (!(before > 0.6f && before < 1.5f) || !(expected > 6.0f && expected < 15.0f)) {
		std::printf("CONTROL FAILED: radii %g and %g\n", before, expected);
		return 2;
	}
	std::printf("CONTROL ok\n");

	WriteGrid(edited, 10.0f); // the same file, exported again ten times larger
	const float after = ImportRadius(edited);
	if (!(after > 0.9f * expected)) {
		std::printf("BUG usd-source-change: expected the changed file's radius %g, got %g (the earlier version's was %g)\n", expected, after, before);
		return 1;
	}
	return 0;
}
}

int main()
{
	const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
	const fs::path root = fs::temp_directory_path() / ("clodbuild_regression_usd_" + std::to_string(stamp));
	std::error_code ec;
	fs::create_directories(root, ec);
	_putenv_s("SARP_CACHE_ROOT", (root / "cache").string().c_str()); // before anything resolves the cache root
	_putenv_s("ORGCLOD_CACHE_PACK", "0");

	auto& scheduler = br::TaskSchedulerManager::GetInstance();
	br::TaskSchedulerManager::Config config;
	config.reserveRenderCpu = false;
	scheduler.Initialize(config);
	int result = 2;
	try {
		result = Run(root);
	} catch (const std::exception& error) {
		std::printf("unexpected exception: %s\n", error.what());
	}
	scheduler.Cleanup();
	fs::remove_all(root, ec);
	return result;
}
