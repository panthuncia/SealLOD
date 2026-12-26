// A NIF replaced under the same game path (a mesh mod installed, removed or reordered) is imported again by the preprocessor's entry
// point, and does not keep the payload an earlier file left in the cache.
//
// BRNifly is a separate program: this executable, started again with --stdio-json, stands in for it. Its "NIF" files hold USD text,
// which it returns with a hash of it, as BRNifly returns its conversion.

#include "rev_test_support.h"

#include <BasicRenderer/Assets/Import/NifLoader.h>

#include <nlohmann/json.hpp>

#include <iostream>
#include <iterator>
#include <string_view>

namespace {
using nlohmann::json;
namespace fs = std::filesystem;

std::string ReadText(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

void WriteText(const fs::path& path, const std::string& text)
{
	std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

std::string Hash(const std::string& text)
{
	std::uint64_t hash = 14695981039346656037ull;
	for (const unsigned char c : text) hash = (hash ^ c) * 1099511628211ull;
	return std::to_string(hash);
}

int Serve()
{
	std::string line;
	while (std::getline(std::cin, line)) {
		const json request = json::parse(line);
		const std::string command = request.value("command", "");
		if (command == "shutdown") break;
		json response{ { "status", "ok" } };
		if (command == "describe-services") {
			response["services"] = json::array({ "nif.convert.usd" });
			response["supportedGames"] = json::array();
			response["diagnostics"] = json::array();
		}
		else if (command == "convert-usd") {
			const std::string text = ReadText(request.value("path", ""));
			response["contentHash"] = Hash(text);
			response["rootLayerText"] = text;
			response["dependencies"] = json::array();
			response["textureSearchRoots"] = json::array();
			response["diagnostics"] = json::array();
			response["timings"] = json::object();
		}
		std::cout << response.dump() << std::endl;
	}
	return 0;
}

NifLoader::PreprocessResult Preprocess(const fs::path& file, const std::string& gamePath, const std::string& sourceVersion = {})
{
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false; // as SARP's preprocessor
	settings.sourceVersion = sourceVersion;
	return NifLoader::PreprocessNifWithCacheKey(file.string(), gamePath, settings);
}

bool CachedFor(const std::string& gamePath, const std::string& sourceVersion)
{
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false;
	settings.sourceVersion = sourceVersion;
	return NifLoader::TryLoadCachedImportedAsset(gamePath, settings).has_value();
}

int Run(const fs::path& root)
{
	const std::string small = rev::UsdGrid(1.0f), large = rev::UsdGrid(10.0f);
	const fs::path rock = root / "rock.nif", other = root / "other.nif";
	const std::string rockPath = "meshes\\rev\\rock.nif", otherPath = "meshes\\rev\\other.nif";
	WriteText(rock, small);
	WriteText(other, large);

	const auto first = Preprocess(rock, rockPath);
	const auto second = Preprocess(other, otherPath);
	if (!first.success || !second.success) std::printf("imports: '%s' '%s'\n", first.failureReason.c_str(), second.failureReason.c_str());
	if (!rev::Control(first.success && first.contentHash.starts_with(Hash(small)), "a NIF imports, under its content's hash")
		|| !rev::Control(second.success && second.contentHash.starts_with(Hash(large)), "another NIF with other content has another hash"))
		return rev::kBroken;
	const auto again = Preprocess(rock, rockPath);
	if (!rev::Control(again.success && again.payloadCacheHit && again.contentHash == first.contentHash, "an unchanged NIF comes from the cache"))
		return rev::kBroken;

	WriteText(rock, large);
	const auto replaced = Preprocess(rock, rockPath);
	if (!replaced.success || !replaced.contentHash.starts_with(Hash(large))) {
		std::printf("BUG rev-1: expected the replaced file's payload (content %s), got %s\n", Hash(large).c_str(), replaced.contentHash.c_str());
		return rev::kBug;
	}
	WriteText(rock, small); // the mod is removed again: both payloads are cached now, and the file on disk says which
	const auto restored = Preprocess(rock, rockPath);
	if (!restored.success || !restored.contentHash.starts_with(Hash(small))) {
		std::printf("BUG rev-1: expected the restored file's payload (content %s), got %s\n", Hash(small).c_str(), restored.contentHash.c_str());
		return rev::kBug;
	}

	// The renderer's path: the host states the version, and the cache answers before any file is resolved. The first copy's payload
	// has this content already, so it must take the new version over, not be missed by every later lookup.
	const auto stated = Preprocess(rock, rockPath, "bsa:a.bsa:100:20");
	const auto statedAgain = Preprocess(rock, rockPath, "bsa:a.bsa:100:20");
	if (!stated.success || stated.cacheHit || !statedAgain.cacheHit || statedAgain.contentHash != restored.contentHash ||
		!CachedFor(rockPath, "bsa:a.bsa:100:20")) {
		std::printf("BUG rev-1: a stated version: expected one import, then hits on content %s, got cacheHit %d then %d, content %s\n",
			restored.contentHash.c_str(), int(stated.cacheHit), int(statedAgain.cacheHit), statedAgain.contentHash.c_str());
		return rev::kBug;
	}
	if (CachedFor(rockPath, "bsa:b.bsa:100:20")) {
		std::printf("BUG rev-1: expected no cached payload for another archive's copy, got one\n");
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main(int argc, char** argv)
{
	if (argc > 1 && std::string_view(argv[1]) == "--stdio-json") return Serve();
	char* self = nullptr;
	if (_get_pgmptr(&self) != 0 || !self) return rev::kBroken;
	_putenv_s("BRNIFLY_EXE", self);
	return rev::Main("rev_replaced_nif", Run);
}
