// A .glb may have a second buffer without a URI when it is EXT_meshopt_compression's fallback ("fallback": true, a placeholder for the
// decompressed data that readers of the extension never read). gltfpack -c and -cc write every .glb so. CPU only.

#include "rev_test_support.h"

#include "Assets/Import/GlTF/GlTFLoader.h"

#include <BasicRenderer/Assets/Import/GlTFGeometryExtractor.h>

#include <nlohmann/json.hpp>

namespace {
using nlohmann::json;
namespace fs = std::filesystem;

void WriteGlb(const fs::path& path, const fs::path& buffer, bool fallback)
{
	std::ifstream in(buffer, std::ios::binary);
	std::string binary{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	json file = json::parse(rev::GridGltfJson("", "[1,1,1,1]"));
	if (fallback) {
		file["extensionsUsed"] = json::array({ "EXT_meshopt_compression" });
		file["extensionsRequired"] = json::array({ "EXT_meshopt_compression" });
		file["buffers"].push_back({ { "byteLength", 16 }, { "extensions", { { "EXT_meshopt_compression", { { "fallback", true } } } } } });
	}
	std::string text = file.dump();
	text.resize((text.size() + 3u) / 4u * 4u, ' ');
	binary.resize((binary.size() + 3u) / 4u * 4u, '\0');
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	const auto word = [&](std::size_t value) {
		const auto bits = static_cast<std::uint32_t>(value);
		out.write(reinterpret_cast<const char*>(&bits), sizeof(bits));
	};
	word(0x46546C67u); word(2u); word(12u + 8u + text.size() + 8u + binary.size());
	word(text.size()); word(0x4E4F534Au); out << text;
	word(binary.size()); word(0x004E4942u); out << binary;
}

bool Loads(const fs::path& file)
{
	try {
		const auto payload = GlTFLoader::LoadImportedAssetFromFile(file.string());
		return payload && payload->meshes.size() == 1u;
	} catch (const std::exception& error) {
		std::printf("%s: %s\n", file.filename().string().c_str(), error.what());
		return false;
	}
}

int Run(const fs::path& root)
{
	rev::WriteGridBuffer(root / "grid.bin", false);
	WriteGlb(root / "plain.glb", root / "grid.bin", false);
	WriteGlb(root / "fallback.glb", root / "grid.bin", true);
	if (!rev::Control(Loads(root / "plain.glb"), "the .glb without a second buffer loads")) return rev::kBroken;
	if (!rev::Control(GlTFGeometryExtractor::ExtractAll((root / "fallback.glb").string()).primitives.size() == 1u,
			"the geometry extractor reads the .glb with the fallback buffer")) return rev::kBroken;
	if (!Loads(root / "fallback.glb")) {
		std::printf("BUG import-F12: expected the .glb with a meshopt fallback buffer to load, got no model\n");
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main()
{
	return rev::Main("import8_glb_meshopt_fallback", Run);
}
