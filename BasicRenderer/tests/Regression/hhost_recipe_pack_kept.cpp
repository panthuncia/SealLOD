// hhost-2: a runtime publish replaces a static recipe pack only when the pack is damaged.
//
// Property (StaticSceneRecipe.cpp, PublishBatches): a damaged index or pack is replaced, as nothing can be read from it or added to it.
// A file that cannot be opened may be whole, and a pack whose checksummed header names another environment is whole: both are left,
// and the publish fails.
#include <BasicRenderer/StaticImport/StaticSceneRecipe.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <process.h>

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace recipe = br::staticimport::recipe;

constexpr recipe::EnvironmentIdentity kOurs{ 11, 22, 33 };
constexpr recipe::EnvironmentIdentity kOther{ 12, 22, 33 };
constexpr std::uint64_t kCells = 16;

recipe::BatchRecipe Cell(std::uint64_t id)
{
	recipe::BatchRecipe result;
	result.key = { 0x3C00000001ull, id };
	result.authoritativeEmpty = true;
	result.sourceFingerprint = id + 1;
	recipe::FinalizeImportCosts(result, 32, br::staticimport::StaticImportSettings{});
	return result;
}

// How many of the first cells a new session finds.
unsigned Hits(const fs::path& root, const recipe::EnvironmentIdentity& identity)
{
	const recipe::Store store(root, identity);
	unsigned hits = 0;
	for (std::uint64_t id = 1; id <= kCells; ++id) hits += store.Load(Cell(id).key).status == recipe::LoadStatus::Hit;
	return hits;
}

bool Preprocess(const fs::path& root, const recipe::EnvironmentIdentity& identity)
{
	std::vector<recipe::BatchRecipe> cells;
	for (std::uint64_t id = 1; id <= kCells; ++id) cells.push_back(Cell(id));
	return recipe::Store(root, identity).PublishBulk(cells).success && Hits(root, identity) == kCells;
}

std::string Bytes(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int Run(const fs::path& scratch)
{
	const auto key = Cell(1).key;
	const auto extra = Cell(kCells + 1);

	// Controls: an append keeps the cells, and a damaged index is replaced.
	const auto control = scratch / "control";
	if (!Preprocess(control, kOurs) || !recipe::Store(control, kOurs).PublishBatch(extra).success || Hits(control, kOurs) != kCells) {
		std::printf("CONTROL failed: a cell added to a preprocessed pack\n");
		return 2;
	}
	std::ofstream(recipe::Store(control, kOurs).IndexPath(key), std::ios::binary | std::ios::trunc) << "damaged";
	if (!recipe::Store(control, kOurs).PublishBatch(extra).success ||
		recipe::Store(control, kOurs).Load(extra.key).status != recipe::LoadStatus::Hit) {
		std::printf("CONTROL failed: a damaged index is not replaced\n");
		return 2;
	}
	std::printf("CONTROL ok: an append keeps %u cells, and a damaged index is replaced\n", static_cast<unsigned>(kCells));

	int result = 0;
	{
		const auto root = scratch / "locked";
		if (!Preprocess(root, kOurs)) { std::printf("CONTROL failed: the pack to lock\n"); return 2; }
		const auto index = recipe::Store(root, kOurs).IndexPath(key);
		// As a scanner or a backup holds it for a moment.
		const HANDLE lock = CreateFileW(index.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (lock == INVALID_HANDLE_VALUE) { std::printf("CONTROL failed: the index cannot be locked\n"); return 2; }
		const auto published = recipe::Store(root, kOurs).PublishBatch(extra);
		CloseHandle(lock);
		const unsigned left = Hits(root, kOurs);
		if (published.success || left != kCells) {
			std::printf("BUG hhost-2: expected a refused publish and %u cells after the index was locked, got %s and %u cells\n",
				static_cast<unsigned>(kCells), published.success ? "success" : "a refusal", left);
			result = 1;
		}
	}
	{
		const auto root = scratch / "other";
		if (!Preprocess(root, kOurs) || !Preprocess(root, kOther)) { std::printf("CONTROL failed: the packs of two environments\n"); return 2; }
		const recipe::Store ours(root, kOurs), other(root, kOther);
		// The two have folders of their own, so only a copied cache folder gives this.
		fs::copy_file(other.PackPath(key), ours.PackPath(key), fs::copy_options::overwrite_existing);
		fs::copy_file(other.IndexPath(key), ours.IndexPath(key), fs::copy_options::overwrite_existing);
		const auto published = recipe::Store(root, kOurs).PublishBatch(extra);
		if (published.success || Bytes(ours.PackPath(key)) != Bytes(other.PackPath(key)) || Bytes(ours.IndexPath(key)) != Bytes(other.IndexPath(key))) {
			std::printf("BUG hhost-2: expected another environment's pack left as it was, got %s\n", published.success ? "it replaced" : "it changed");
			result = 1;
		}
	}
	if (result == 0) std::printf("ok: a locked index and another environment's pack are left alone\n");
	return result;
}
}

int main()
{
	try {
		const auto scratch = fs::temp_directory_path() / ("hhost_recipe_pack_" + std::to_string(_getpid()));
		const int result = Run(scratch);
		std::error_code ec;
		fs::remove_all(scratch, ec);
		return result;
	} catch (const std::exception& error) {
		std::printf("CONTROL failed: %s\n", error.what());
		return 2;
	}
}
