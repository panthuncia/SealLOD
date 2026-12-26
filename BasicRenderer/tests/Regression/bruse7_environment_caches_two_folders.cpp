// Two HDRIs of one name in different folders (two hosts, or two copies of one, that share the cache folder): each environment's clean-up
// of superseded cubemaps (RemoveSupersededEnvironmentCaches, called at each EnvironmentManager::SetFromHDRI) must leave the other's files,
// and still delete those of an earlier copy of its own HDRI and those of older file names.
// Expected values: the comment of RemoveSupersededEnvironmentCaches (EnvironmentManager.h).
// CPU only: files of a few bytes in a temporary folder, deleted at the end.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "Lighting/Environment/EnvironmentManager.h"

namespace fs = std::filesystem;

namespace {

void Write(const fs::path& path, const char* text) { std::ofstream(path, std::ios::binary) << text; }

int Test(const fs::path& root) {
	const fs::path caches = root / "caches", first = root / "a" / "sky.hdr", second = root / "b" / "sky.hdr";
	for (const auto& folder : { caches, first.parent_path(), second.parent_path() }) fs::create_directories(folder);
	Write(first, "one");
	Write(second, "another");
	const auto cache = [&](const std::wstring& key) { return caches / (key + L"_environment_bc6h.dds"); };

	// Before and after the first HDRI is replaced.
	const auto replaced = cache(EnvironmentCacheKey(L"sky", first));
	Write(first, "a new one");
	const auto key = EnvironmentCacheKey(L"sky", first);
	const auto own = cache(key), other = cache(EnvironmentCacheKey(L"sky", second)), older = cache(L"sky_100_200");
	for (const auto& path : { replaced, own, other, older }) Write(path, "x");
	if (own == other || own == replaced || !fs::exists(own) || !fs::exists(other) || !fs::exists(replaced) || !fs::exists(older)) {
		std::printf("CONTROL broken: four different cache files are expected\n");
		return 2;
	}

	RemoveSupersededEnvironmentCaches(caches, L"sky", key);
	if (!fs::exists(own) || fs::exists(replaced) || fs::exists(older)) {
		std::printf("CONTROL broken: own cache kept %d, the replaced copy's kept %d, the older name's kept %d; expected 1, 0, 0\n",
			fs::exists(own), fs::exists(replaced), fs::exists(older));
		return 2;
	}
	std::printf("CONTROL ok: an environment keeps its own cache and deletes the replaced copy's and the older name's\n");
	if (!fs::exists(other)) {
		std::printf("BUG bruse-H1: expected the cache of the HDRI of the same name in another folder to stay, got it deleted\n");
		return 1;
	}
	return 0;
}

} // namespace

int main() {
	const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
	const fs::path root = fs::temp_directory_path() / ("bruse_environment_caches_" + std::to_string(stamp));
	int result = 2;
	try {
		result = Test(root);
	} catch (const std::exception& error) {
		std::printf("CONTROL broken: %s\n", error.what());
	}
	std::error_code error;
	fs::remove_all(root, error);
	return result;
}
