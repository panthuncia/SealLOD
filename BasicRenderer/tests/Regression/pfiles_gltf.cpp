// The glTF readers on damaged files: the GLB container, the JSON's numbers, accessors, EXT_meshopt_compression, skins and animations.
//
// Properties and their reasons (glTF 2.0: 3.6 accessors and buffer views, 4 GLB; GlTFGeometryExtractor::ExtractAll throws for a file it
// cannot read, LoadImportedAssetFromFile gives nothing or throws):
//  - an intact file gives its one mesh; a GLB cut short is refused;
//  - whatever a count, offset, stride, length or index says, reading returns or throws std::exception: no access outside the buffers;
//  - no count asks for memory the file cannot fill (an accessor's elements lie inside its buffer view, so the file bounds them).
//    A compressed view is the exception: its decoded size is the file's to state, so those cases have a larger limit.
// Mutation each would catch: offset + length compared after it wrapped; a vector sized by accessor.count before the view is checked.

#include "pfiles_support.h"
#include "rev_test_support.h"

#include "Assets/Import/GlTF/GlTFLoader.h"

#include <BasicRenderer/Assets/Import/GlTFGeometryExtractor.h>

#include <nlohmann/json.hpp>

#include <meshoptimizer.h>

using namespace pfiles;

namespace {
using nlohmann::json;

void StartRenderer(Context& context)
{
	_putenv_s("SARP_CACHE_ROOT", (context.root / "cache").string().c_str()); // before anything resolves the cache root
	_putenv_s("ORGCLOD_CACHE_PACK", "0");
	br::TaskSchedulerManager::Config config;
	config.reserveRenderCpu = false;
	br::TaskSchedulerManager::GetInstance().Initialize(config);
}

// The number of meshes read, or the refusal.
std::string Extract(const fs::path& path, std::size_t& primitives)
{
	primitives = 0;
	try {
		primitives = GlTFGeometryExtractor::ExtractAll(path.string()).primitives.size();
		return {};
	} catch (const std::exception& error) {
		return std::string("refused: ") + error.what();
	}
}

std::string Load(const fs::path& path, bool& loaded)
{
	loaded = false;
	try {
		const auto payload = GlTFLoader::LoadImportedAssetFromFile(path.string());
		loaded = payload && !payload->meshes.empty();
		return {};
	} catch (const std::exception& error) {
		return std::string("refused: ") + error.what();
	}
}

void WriteJson(const fs::path& path, const json& document)
{
	const std::string text = document.dump();
	WriteFile(path, Bytes(text.begin(), text.end()));
}

// Values put in place of each number. A few equal the intact value; those cases only read the file again.
std::vector<json> HostileNumbers()
{
	return { json(0u), json(1u), json(3u), json(0xFFFFFFFFull), json(0x80000000ull), json(1ull << 40), json(1ull << 61), json(1ull << 63), json(~0ull - 3), json(~0ull), json(-1), json(1.5e300),
		json("text"), json(nullptr) };
}

// One case per number of the document and hostile value, and one per member taken out. Only below the given top-level names.
void AddJsonDamage(Context& context, const std::string& name, const json& document, const std::vector<std::string>& below, const fs::path& path,
	std::size_t limit, const std::function<void()>& read)
{
	const json flat = document.flatten();
	const auto add = [&](const std::string& what, json damaged) {
		context.Add(name + ", " + what, 4096, [path, damaged = std::move(damaged), read]() -> std::string {
			WriteJson(path, damaged);
			read();
			return {};
		}, limit);
	};
	for (const auto& [pointer, value] : flat.items()) {
		if (std::ranges::none_of(below, [&](const std::string& top) { return pointer.starts_with("/" + top + "/"); })) continue;
		const json::json_pointer at(pointer);
		if (value.is_number()) {
			for (const json& hostile : HostileNumbers()) {
				json damaged = document;
				damaged[at] = hostile;
				add(pointer + " = " + hostile.dump(), std::move(damaged));
			}
		}
		if (const std::string& member = at.back(); !member.empty() && member.find_first_not_of("0123456789") != std::string::npos) {
			json damaged = document;
			damaged[at.parent_pointer()].erase(member);
			add("without " + pointer, std::move(damaged));
		}
	}
}

void PrepareGlb(Context& context)
{
	StartRenderer(context);
	const fs::path path = context.root / "grid.glb";
	rev::WriteGridGlb(path, false);
	std::size_t primitives = 0;
	const std::string control = Extract(path, primitives);
	if (!context.Control(primitives == 1, "a GLB grid gives one primitive " + control)) return;
	context.AddDamaged("GLB", ReadFile(path), 20, [path](const Bytes& bytes, const Damage& damage) -> std::string {
		WriteFile(path, bytes);
		std::size_t got = 0;
		(void)Extract(path, got);
		return damage.type == Damage::Type::Truncate && got != 0 ? "a mesh from a cut file" : "";
	});
}

void PrepareAccessors(Context& context)
{
	StartRenderer(context);
	const fs::path path = context.root / "grid.gltf";
	rev::WriteGridBuffer(context.root / "grid.bin", false);
	const json document = json::parse(rev::GridGltfJson("grid.bin", "[1,1,1,1]"));
	std::size_t primitives = 0;
	WriteJson(path, document);
	const std::string control = Extract(path, primitives);
	if (!context.Control(primitives == 1, "a glTF grid gives one primitive " + control)) return;
	const auto read = [path] { std::size_t got = 0; (void)Extract(path, got); };
	// Strides, which the intact file leaves out. 2^64 - 4 with the offsets below makes start + length wrap to a small number.
	for (int view = 0; view < 3; ++view) {
		for (const std::uint64_t stride : { 1ull, 2ull, 3ull, 13ull, 256ull, 1ull << 32, 1ull << 63, ~0ull - 3, ~0ull - 11, ~0ull }) {
			for (const int count : { 0, 2 }) {
				json damaged = document;
				damaged["bufferViews"][view]["byteStride"] = stride;
				if (count) for (auto& accessor : damaged["accessors"]) accessor["count"] = count;
				context.Add(Format("view %d with byteStride 0x%llx%s", view, static_cast<unsigned long long>(stride), count ? ", accessors of 2" : ""), 4096,
					[path, damaged, read]() -> std::string { WriteJson(path, damaged); read(); return {}; });
			}
		}
	}
	// Index values past the vertices.
	const Bytes buffer = ReadFile(context.root / "grid.bin");
	for (const std::uint16_t index : { std::uint16_t(25), std::uint16_t(1000), std::uint16_t(0xFFFF) }) {
		for (const std::size_t place : { std::size_t(0), std::size_t(50), std::size_t(95) }) {
			for (const bool normals : { true, false }) {
				Bytes damaged = buffer;
				Patch(damaged, 600 + place * 2, index);
				json other = document;
				other["buffers"][0]["uri"] = "indices.bin";
				if (!normals) other["meshes"][0]["primitives"][0]["attributes"].erase("NORMAL");
				context.Add(Format("index %zu names vertex %u of 25%s", place, index, normals ? "" : ", normals generated"), 4096,
					[path, damaged, other, read, bin = context.root / "indices.bin"]() -> std::string {
						WriteFile(bin, damaged);
						WriteJson(path, other);
						read();
						return {};
					});
			}
		}
	}
	AddJsonDamage(context, "glTF", document, { "accessors", "bufferViews", "buffers", "meshes" }, path, 0, read);
	json bare = document; // no indices, so the vertex count alone sizes them
	bare["meshes"][0]["primitives"][0].erase("indices");
	AddJsonDamage(context, "glTF without indices", bare, { "accessors" }, path, 0, read);
}

// ---- EXT_meshopt_compression ----

struct View {
	Bytes data;
	std::size_t stride, count;
	const char* mode;
	const char* filter = "NONE";
};

// The grid with all three views compressed.
json CompressedGrid(const fs::path& folder, const std::string& bin, const std::vector<View>& views)
{
	json document = json::parse(rev::GridGltfJson(bin, "[1,1,1,1]"));
	document["extensionsUsed"] = document["extensionsRequired"] = json::array({ "EXT_meshopt_compression" });
	Bytes buffer;
	std::size_t plain = 0;
	for (std::size_t i = 0; i < views.size(); ++i) {
		const View& view = views[i];
		while (buffer.size() % 4) buffer.push_back(0);
		json& out = document["bufferViews"][i];
		out["buffer"] = 1;
		out["byteOffset"] = plain;
		out["byteLength"] = view.count * view.stride;
		out["extensions"]["EXT_meshopt_compression"] = { { "buffer", 0 }, { "byteOffset", buffer.size() }, { "byteLength", view.data.size() },
			{ "byteStride", view.stride }, { "count", view.count }, { "mode", view.mode }, { "filter", view.filter } };
		plain += (view.count * view.stride + 3) / 4 * 4;
		buffer.insert(buffer.end(), view.data.begin(), view.data.end());
	}
	document["buffers"][0]["byteLength"] = buffer.size();
	document["buffers"].push_back({ { "byteLength", plain }, { "extensions", { { "EXT_meshopt_compression", { { "fallback", true } } } } } });
	WriteFile(folder / bin, buffer);
	return document;
}

Bytes EncodeVertices(const void* data, std::size_t count, std::size_t stride)
{
	Bytes out(meshopt_encodeVertexBufferBound(count, stride));
	out.resize(meshopt_encodeVertexBufferLevel(out.data(), out.size(), data, count, stride, 2, 0));
	return out;
}

Bytes EncodeIndices(const std::vector<unsigned int>& indices, std::size_t vertices)
{
	Bytes out(meshopt_encodeIndexBufferBound(indices.size(), vertices));
	out.resize(meshopt_encodeIndexBuffer(out.data(), out.size(), indices.data(), indices.size()));
	return out;
}

Bytes EncodeSequence(const std::vector<unsigned int>& indices, std::size_t vertices)
{
	Bytes out(meshopt_encodeIndexSequenceBound(indices.size(), vertices));
	out.resize(meshopt_encodeIndexSequence(out.data(), out.size(), indices.data(), indices.size()));
	return out;
}

void PrepareMeshopt(Context& context)
{
	StartRenderer(context);
	meshopt_encodeIndexVersion(1);
	const fs::path path = context.root / "packed.gltf";
	rev::WriteGridBuffer(context.root / "grid.bin", false);
	const Bytes grid = ReadFile(context.root / "grid.bin");
	std::vector<unsigned int> indices(96);
	for (std::size_t i = 0; i < indices.size(); ++i) indices[i] = Peek<std::uint16_t>(grid, 600 + i * 2);
	const std::vector<View> views{ { EncodeVertices(grid.data(), 25, 12), 12, 25, "ATTRIBUTES" }, { EncodeVertices(grid.data() + 300, 25, 12), 12, 25, "ATTRIBUTES" },
		{ EncodeIndices(indices, 25), 2, 96, "TRIANGLES" } };
	const json document = CompressedGrid(context.root, "packed.bin", views);
	WriteJson(path, document);
	std::size_t primitives = 0;
	const std::string control = Extract(path, primitives);
	if (!context.Control(primitives == 1, "a meshopt-compressed grid gives one primitive " + control)) return;
	const auto read = [path] { std::size_t got = 0; (void)Extract(path, got); };

	// The decoders write by the mode's and the filter's own element size; the extension allows only strides that match it. The
	// blocks are large, so what is written past them is unmapped memory and not a neighbour's.
	const auto add = [&](const std::string& what, std::size_t changed, View view) {
		auto damaged = std::make_shared<std::vector<View>>(views);
		(*damaged)[changed] = std::move(view);
		context.Add("meshopt, " + what, 1 << 22, [path, damaged, read, folder = context.root]() -> std::string {
			WriteJson(path, CompressedGrid(folder, "packed_other.bin", *damaged));
			read();
			return {};
		}, std::size_t(512) << 20);
	};
	std::vector<unsigned int> many(3 * 400000);
	for (std::size_t i = 0; i < many.size(); ++i) many[i] = indices[i % indices.size()];
	const Bytes manyIndices = EncodeIndices(many, 25);
	add("1200000 indices with byteStride 1", 2, { manyIndices, 1, many.size(), "TRIANGLES" });
	add("1200000 indices with byteStride 3", 2, { manyIndices, 3, many.size(), "TRIANGLES" });
	const Bytes flat(std::size_t(400000) * 8, 0);
	add("400000 quaternions with byteStride 4", 1, { EncodeVertices(flat.data(), 400000, 4), 4, 400000, "ATTRIBUTES", "QUATERNION" });
	add("octahedral normals with byteStride 12", 1, { views[1].data, 12, 25, "ATTRIBUTES", "OCTAHEDRAL" });
	add("vertices with byteStride 512", 0, { Bytes(4096, 0xA0), 512, 25, "ATTRIBUTES" });
	add("vertices with byteStride 6", 0, { views[0].data, 6, 25, "ATTRIBUTES" });
	add("indices whose count is not a multiple of 3", 2, { views[2].data, 2, 95, "TRIANGLES" });
	add("a sequence of 1200000 indices with byteStride 1", 2, { EncodeSequence(many, 25), 1, many.size(), "INDICES" });
	for (int view = 0; view < 3; ++view) {
		json damaged = document; // count * byteStride wraps to 0
		auto& extension = damaged["bufferViews"][view]["extensions"]["EXT_meshopt_compression"];
		extension["count"] = 1ull << 62;
		extension["byteStride"] = 4;
		context.Add(Format("meshopt view %d of 2^62 elements of 4 bytes", view), 4096, [path, damaged, read]() -> std::string { WriteJson(path, damaged); read(); return {}; });
	}
	AddJsonDamage(context, "meshopt glTF", document, { "bufferViews" }, path, std::size_t(512) << 20, read);
	WriteJson(context.root / "stream.gltf", document);
	const fs::path stream = context.root / "packed.bin", intact = context.root / "stream.gltf";
	context.AddDamaged("meshopt stream", ReadFile(stream), 0, [stream, intact](const Bytes& bytes, const Damage&) -> std::string {
		WriteFile(stream, bytes);
		std::size_t got = 0;
		(void)Extract(intact, got);
		return {};
	});
}

// ---- Skins and animations ----

void PrepareSkin(Context& context)
{
	StartRenderer(context);
	const fs::path path = context.root / "skinned.gltf", bin = context.root / "skinned.bin";
	rev::WriteGridBuffer(bin, false);
	Bytes buffer = ReadFile(bin);
	json document = json::parse(rev::GridGltfJson("skinned.bin", "[1,1,1,1]"));
	const auto view = [&](const char* type, int component, int count, const auto& write) {
		const std::size_t from = buffer.size();
		write();
		document["accessors"].push_back({ { "bufferView", document["bufferViews"].size() }, { "componentType", component }, { "count", count }, { "type", type } });
		document["bufferViews"].push_back({ { "buffer", 0 }, { "byteOffset", from }, { "byteLength", buffer.size() - from } });
	};
	view("VEC4", 5121, 25, [&] { for (int i = 0; i < 25; ++i) Put(buffer, 0u); });
	view("VEC4", 5126, 25, [&] { for (int i = 0; i < 25; ++i) Put(buffer, 1.0f), Put(buffer, 0.0f), Put(buffer, 0.0f), Put(buffer, 0.0f); });
	view("MAT4", 5126, 1, [&] { for (int i = 0; i < 16; ++i) Put(buffer, i % 5 ? 0.0f : 1.0f); });
	view("SCALAR", 5126, 2, [&] { Put(buffer, 0.0f), Put(buffer, 1.0f); });
	view("VEC3", 5126, 2, [&] { for (int i = 0; i < 6; ++i) Put(buffer, static_cast<float>(i)); });
	view("VEC4", 5126, 2, [&] { for (int i = 0; i < 8; ++i) Put(buffer, i % 4 == 3 ? 1.0f : 0.0f); });
	document["buffers"][0]["byteLength"] = buffer.size();
	auto& attributes = document["meshes"][0]["primitives"][0]["attributes"];
	attributes["JOINTS_0"] = 3;
	attributes["WEIGHTS_0"] = 4;
	document["skins"] = json::array({ { { "joints", json::array({ 2 }) }, { "inverseBindMatrices", 5 } } });
	document["nodes"] = json::array({ { { "children", json::array({ 1, 2 }) } }, { { "mesh", 0 }, { "skin", 0 } }, { { "name", "joint" } } });
	document["animations"] = json::array({ { { "samplers", json::array({ { { "input", 6 }, { "output", 7 } }, { { "input", 6 }, { "output", 8 } } }) },
		{ "channels", json::array({ { { "sampler", 0 }, { "target", { { "node", 2 }, { "path", "translation" } } } },
			{ { "sampler", 1 }, { "target", { { "node", 2 }, { "path", "rotation" } } } } }) } } });
	WriteFile(bin, buffer);
	WriteJson(path, document);
	bool loaded = false;
	const std::string control = Load(path, loaded);
	if (!context.Control(loaded, "a skinned and animated grid loads " + control)) return;
	const auto read = [path] { bool got = false; (void)Load(path, got); };
	// The mesh's own views are the suites above; here everything else.
	json rest = document;
	AddJsonDamage(context, "skinned glTF", rest, { "skins", "nodes", "animations", "scenes" }, path, 0, read);
	const json flat = document.flatten();
	for (const auto& [pointer, value] : flat.items()) {
		int index = -1;
		if (!value.is_number() || (std::sscanf(pointer.c_str(), "/accessors/%d/", &index) != 1 && std::sscanf(pointer.c_str(), "/bufferViews/%d/", &index) != 1) || index < 3)
			continue;
		for (const json& hostile : HostileNumbers()) {
			json damaged = document;
			damaged[json::json_pointer(pointer)] = hostile;
			context.Add("skinned glTF, " + pointer + " = " + hostile.dump(), 4096, [path, damaged, read]() -> std::string { WriteJson(path, damaged); read(); return {}; });
		}
	}
	for (int target = 5; target < 9; ++target) {
		for (const std::uint64_t stride : { 1ull << 63, ~0ull - 3, ~0ull }) {
			json damaged = document;
			damaged["bufferViews"][target]["byteStride"] = stride;
			context.Add(Format("skinned glTF, view %d with byteStride 0x%llx", target, static_cast<unsigned long long>(stride)), 4096,
				[path, damaged, read]() -> std::string { WriteJson(path, damaged); read(); return {}; });
		}
	}
}
}

int main()
{
	return Main("pfiles_gltf", {
		{ "glb", PrepareGlb },
		{ "accessors", PrepareAccessors },
		{ "meshopt", PrepareMeshopt },
		{ "skin", PrepareSkin },
	}, 19.0);
}
