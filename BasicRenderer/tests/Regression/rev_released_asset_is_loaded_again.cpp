// An asset library forgets an asset that nobody uses, keeps one whose parts are held, and loads a forgotten one again
// (IStaticAssetSource::ReleaseAsset). CPU only.

#include "rev_test_support.h"

#include <chrono>
#include <thread>

#include <BasicRenderer/StaticImport/ImportedAssetLibrary.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>

namespace {
namespace fs = std::filesystem;
using namespace br::staticimport;
using namespace std::chrono_literals;

StaticAssetParts Load(ImportedAssetLibrary& library, const std::string& key)
{
	const auto end = std::chrono::steady_clock::now() + 20s;
	while (std::chrono::steady_clock::now() < end) {
		(void)library.QueueOrPollRenderableAsset(key);
		if (library.PublishRenderableAssetIfReady(key) == StaticAssetStatus::Ready) return library.TryGetReadyParts(key, {});
		std::this_thread::sleep_for(2ms);
	}
	return nullptr;
}

int Bug(const char* what)
{
	std::printf("BUG: %s\n", what);
	return rev::kBug;
}

int Run(const fs::path& root)
{
	rev::WriteGridGltf(root / "grid.gltf", "grid.bin", "[1,1,1,1]");
	rev::WriteGridBuffer(root / "grid.bin", false);
	ImportedAssetLibrary library;
	const auto file = (root / "grid.gltf").generic_string();
	const auto partKey = ImportedAssetLibrary::MakePartAssetKey(file, 0u);
	std::vector<std::shared_ptr<const void>> released;

	if (!library.ReleaseAsset(file, {}, released) || !released.empty()) return Bug("an asset that was never asked for has nothing to release");
	(void)library.QueueOrPollRenderableAsset(file);
	if (library.PublishRenderableAssetIfReady(file) != StaticAssetStatus::Ready && library.ReleaseAsset(file, {}, released)) {
		// Published by nobody since, so it was loading or waited to be published.
		return Bug("an asset is not released while it loads");
	}
	auto parts = Load(library, file);
	if (!rev::Control(parts && parts->size() == 1u, "the file loads")) return rev::kBroken;
	const std::weak_ptr<Mesh> mesh = (*parts)[0].meshes[0];

	if (library.ReleaseAsset(file, {}, released) || !library.TryGetReadyParts(file, {})) return Bug("an asset whose parts are held stays");
	auto part = Load(library, partKey);
	if (!part) return Bug("the part has a key of its own");
	parts.reset();
	if (!library.ReleaseAsset(file, {}, released) || !library.TryGetReadyParts(partKey, {})) return Bug("the file stays for its other key");
	if (library.ReleaseAsset(partKey, {}, released)) return Bug("a part that is held stays");
	part.reset();
	if (!library.ReleaseAsset(partKey, {}, released) || released.size() != 1u) return Bug("the file goes with its last key");
	if (library.TryGetReadyParts(file, {}) || library.TryGetReadyParts(partKey, {})) return Bug("a released asset is gone");
	if (mesh.expired()) return Bug("the caller destroys what was released");
	released.clear();
	if (!mesh.expired()) return Bug("nothing keeps the mesh of a released asset");

	const auto again = Load(library, file);
	if (!again || again->size() != 1u) return Bug("a released asset loads again");
	return rev::kPass;
}
}

int main()
{
	br::TaskSchedulerManager::GetInstance().Initialize();
	const int result = rev::Main("rev_released_asset", Run);
	br::TaskSchedulerManager::GetInstance().Cleanup();
	return result;
}
