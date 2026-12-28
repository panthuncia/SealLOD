// Shared by the rev_ tests: a scratch folder with its own caches, the task scheduler, and small glTF and USD grids.
// Exit codes: 0 pass, 1 the bug is there, 2 the setup or a control is broken, 77 skipped. CPU only.
#pragma once

#include <BasicRenderer/Streaming/TaskScheduler.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <process.h>

namespace rev {
namespace fs = std::filesystem;
inline constexpr int kPass = 0, kBug = 1, kBroken = 2;

inline bool Control(bool holds, const char* what)
{
	std::printf(holds ? "CONTROL ok: %s\n" : "CONTROL BROKEN: %s\n", what);
	return holds;
}

// Runs test(folder) with the caches in a new temporary folder and the scheduler up.
template<class Test>
int Main(const char* name, Test&& test)
{
	const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
	// The process id: tests that start side by side can read the same tick.
	const fs::path root = fs::temp_directory_path() / (std::string(name) + "_" + std::to_string(_getpid()) + "_" + std::to_string(stamp));
	std::error_code ec;
	fs::create_directories(root, ec);
	_putenv_s("SARP_CACHE_ROOT", (root / "cache").string().c_str()); // before anything resolves the cache root
	_putenv_s("ORGCLOD_CACHE_PACK", "0");

	auto& scheduler = br::TaskSchedulerManager::GetInstance();
	br::TaskSchedulerManager::Config config;
	config.reserveRenderCpu = false;
	scheduler.Initialize(config);
	int result = kBroken;
	try {
		result = test(root);
	} catch (const std::exception& error) {
		std::printf("CONTROL BROKEN: exception: %s\n", error.what());
	}
	scheduler.Cleanup();
	fs::remove_all(root, ec);
	return result;
}

inline constexpr int kGrid = 4; // quads a side

// The binary buffer of a flat grid over [-1, 1]^2: positions, normals, then 16-bit indices. As a disc, every point moves
// towards the centre onto a circle; the points on the axes stay, so the bounding box and every accessor are the same.
inline void WriteGridBuffer(const fs::path& path, bool disc)
{
	std::vector<float> floats;
	for (int y = 0; y <= kGrid; ++y) {
		for (int x = 0; x <= kGrid; ++x) {
			const float px = 2.0f * x / kGrid - 1.0f, py = 2.0f * y / kGrid - 1.0f;
			const float length = std::hypot(px, py);
			const float scale = disc && length > 0.0f ? (std::max)(std::fabs(px), std::fabs(py)) / length : 1.0f;
			floats.insert(floats.end(), { px * scale, py * scale, 0.0f });
		}
	}
	for (int i = 0; i < (kGrid + 1) * (kGrid + 1); ++i) floats.insert(floats.end(), { 0.0f, 0.0f, 1.0f });
	std::vector<std::uint16_t> indices;
	for (int y = 0; y < kGrid; ++y) {
		for (int x = 0; x < kGrid; ++x) {
			const int a = y * (kGrid + 1) + x, b = a + 1, c = a + kGrid + 2, d = a + kGrid + 1;
			for (const int index : { a, b, c, a, c, d }) indices.push_back(static_cast<std::uint16_t>(index));
		}
	}
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(floats.data()), static_cast<std::streamsize>(floats.size() * sizeof(float)));
	out.write(reinterpret_cast<const char*>(indices.data()), static_cast<std::streamsize>(indices.size() * sizeof(std::uint16_t)));
}

// The glTF JSON of a grid buffer, with one material of the given base colour factor (a JSON array). An empty buffer name is a .glb's own.
inline std::string GridGltfJson(const std::string& buffer, const std::string& baseColor)
{
	constexpr int vertices = (kGrid + 1) * (kGrid + 1), indices = kGrid * kGrid * 6, floats = vertices * 12;
	const auto number = [](int value) { return std::to_string(value); };
	std::ostringstream out;
	out << "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
		<< "\"buffers\":[{" << (buffer.empty() ? "" : "\"uri\":\"" + buffer + "\",") << "\"byteLength\":" << number(2 * floats + indices * 2) << "}],"
		<< "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" << number(floats) << "},"
		<< "{\"buffer\":0,\"byteOffset\":" << number(floats) << ",\"byteLength\":" << number(floats) << "},"
		<< "{\"buffer\":0,\"byteOffset\":" << number(2 * floats) << ",\"byteLength\":" << number(indices * 2) << "}],"
		<< "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":" << number(vertices)
		<< ",\"type\":\"VEC3\",\"min\":[-1,-1,0],\"max\":[1,1,0]},"
		<< "{\"bufferView\":1,\"componentType\":5126,\"count\":" << number(vertices) << ",\"type\":\"VEC3\"},"
		<< "{\"bufferView\":2,\"componentType\":5123,\"count\":" << number(indices) << ",\"type\":\"SCALAR\"}],"
		<< "\"materials\":[{\"name\":\"grid\",\"pbrMetallicRoughness\":{\"baseColorFactor\":" << baseColor << ",\"metallicFactor\":0}}],"
		<< "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1},\"indices\":2,\"material\":0}]}]}";
	return out.str();
}

// The .gltf of a grid buffer beside it.
inline void WriteGridGltf(const fs::path& path, const std::string& buffer, const std::string& baseColor)
{
	std::ofstream(path, std::ios::trunc) << GridGltfJson(buffer, baseColor);
}

// The same grid as a .glb, whose binary chunk holds the buffer.
inline void WriteGridGlb(const fs::path& path, bool disc)
{
	const fs::path buffer = path.string() + ".tmp";
	WriteGridBuffer(buffer, disc);
	std::string binary;
	{
		std::ifstream in(buffer, std::ios::binary);
		binary.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}
	fs::remove(buffer);
	std::string json = GridGltfJson("", "[1,1,1,1]");
	json.resize((json.size() + 3u) / 4u * 4u, ' ');
	binary.resize((binary.size() + 3u) / 4u * 4u, '\0');
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	const auto word = [&](std::size_t value) {
		const auto bits = static_cast<std::uint32_t>(value);
		out.write(reinterpret_cast<const char*>(&bits), sizeof(bits));
	};
	word(0x46546C67u); word(2u); word(12u + 8u + json.size() + 8u + binary.size());
	word(json.size()); word(0x4E4F534Au); out << json;
	word(binary.size()); word(0x004E4942u); out << binary;
}

// A flat grid of the given size as USD text, one mesh.
inline std::string UsdGrid(float size)
{
	std::string text = "#usda 1.0\n(\n    defaultPrim = \"Grid\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n\ndef Mesh \"Grid\"\n{\n"
		"    uniform token subdivisionScheme = \"none\"\n    int[] faceVertexCounts = [";
	for (int i = 0; i < kGrid * kGrid; ++i) text += i ? ", 4" : "4";
	text += "]\n    int[] faceVertexIndices = [";
	for (int y = 0; y < kGrid; ++y) {
		for (int x = 0; x < kGrid; ++x) {
			const int a = y * (kGrid + 1) + x;
			for (const int index : { a, a + 1, a + kGrid + 2, a + kGrid + 1 }) text += (index == 0 ? "" : ", ") + std::to_string(index);
		}
	}
	text += "]\n    point3f[] points = [";
	for (int y = 0; y <= kGrid; ++y) {
		for (int x = 0; x <= kGrid; ++x)
			text += std::string(x + y ? ", " : "") + "(" + std::to_string(size * x / kGrid) + ", " + std::to_string(size * y / kGrid) + ", 0)";
	}
	text += "]\n    normal3f[] normals = [";
	for (int i = 0; i < (kGrid + 1) * (kGrid + 1); ++i) text += i ? ", (0, 0, 1)" : "(0, 0, 1)";
	text += "] (\n        interpolation = \"vertex\"\n    )\n}\n";
	return text;
}
}
