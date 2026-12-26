// A glTF URI is percent-encoded (glTF 2.0, 2.8): "my%20mesh.bin" names the file "my mesh.bin" beside the .gltf, as exporters write it.

#include "rev_test_support.h"

#include <BasicRenderer/Assets/Import/GlTFGeometryExtractor.h>

namespace {
namespace fs = std::filesystem;

// Whether the grid loads, with its one primitive.
bool Loads(const fs::path& file)
{
	try {
		return GlTFGeometryExtractor::ExtractAll(file.string()).primitives.size() == 1u;
	} catch (const std::exception& error) {
		std::printf("%s: %s\n", file.filename().string().c_str(), error.what());
		return false;
	}
}

std::string DataUri(const fs::path& file)
{
	std::ifstream in(file, std::ios::binary);
	std::string bytes{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	const std::size_t size = bytes.size();
	bytes.resize((size + 2u) / 3u * 3u);
	const char* digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string text;
	for (std::size_t i = 0; i < bytes.size(); i += 3u) {
		const auto at = [&](std::size_t k) { return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i + k])); };
		const std::uint32_t group = at(0) << 16u | at(1) << 8u | at(2);
		for (std::uint32_t k = 0; k < 4u; ++k) text += digits[group >> (18u - 6u * k) & 63u];
	}
	for (std::size_t i = size; i < bytes.size(); ++i) text[text.size() - (bytes.size() - i)] = '=';
	return "data:application/octet-stream;base64," + text;
}

int Run(const fs::path& root)
{
	rev::WriteGridBuffer(root / "mesh.bin", false);
	rev::WriteGridBuffer(root / "my mesh.bin", false);
	rev::WriteGridGltf(root / "plain.gltf", "mesh.bin", "[1,1,1,1]");
	rev::WriteGridGltf(root / "escaped.gltf", "my%20mesh.bin", "[1,1,1,1]");
	if (!rev::Control(Loads(root / "plain.gltf"), "a glTF whose buffer has a plain name loads")) return rev::kBroken;
	rev::WriteGridGltf(root / "data.gltf", DataUri(root / "mesh.bin"), "[1,1,1,1]");
	if (!rev::Control(Loads(root / "data.gltf"), "a glTF whose buffer is a data URI loads")) return rev::kBroken;
	if (!Loads(root / "escaped.gltf")) {
		std::printf("BUG asset-5: expected uri \"my%%20mesh.bin\" to load \"my mesh.bin\", got no mesh\n");
		return rev::kBug;
	}
	// A real name with a percent sign: decoded once, not until no escape is left.
	rev::WriteGridBuffer(root / "50%20off.bin", false);
	rev::WriteGridGltf(root / "percent.gltf", "50%2520off.bin", "[1,1,1,1]");
	if (!Loads(root / "percent.gltf")) {
		std::printf("BUG asset-5: expected uri \"50%%2520off.bin\" to load \"50%%20off.bin\", got no mesh\n");
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main()
{
	return rev::Main("asset_gltf_escaped_uri", Run);
}
