// The NIF payload cache's reader on damaged files.
//
// Properties and their reasons (NifLoader::TryLoadCachedImportedAsset gives an asset or nothing, and nothing makes the caller import the
// NIF again; PreprocessNifWithCacheKey is that caller):
//  - the payload an import wrote is found again, with the mesh the source has;
//  - a payload cut short is not a payload: its last field is always read, so every shorter file must be refused;
//  - a damaged payload is refused or gives an asset; it does not crash, throw (a throw skips the new import) or ask for memory that the
//    file cannot fill;
//  - a skeleton stored in the payload whose parents name no joint is refused. Loops and unequal counts have a stated fallback in
//    Skeleton (a warning, then roots or index order), so those only must not crash.
//  - a material encoded on its own (EncodeMaterial, for a merged mesh's palette) decodes to one that encodes to the same bytes, and damaged
//    bytes give none or some material, never one from bytes cut short.
// The format has no checksum, so a flipped byte that still reads as a payload is not judged here.
// Mutation each would catch: a count used before it is compared with what is left of the file; a parent index used unchecked.
//
// BRNifly is a separate program: this executable, started again with --stdio-json, stands in for it and returns the "NIF"'s text as USD.

#include "pfiles_support.h"
#include "rev_test_support.h"

#include <BasicRenderer/Assets/Import/NifLoader.h>
#include <BasicRenderer/Assets/Material.h>

#include <nlohmann/json.hpp>

#include <iostream>
#include <stdexcept>

using namespace pfiles;

namespace {
using nlohmann::json;

const std::string kGamePath = "meshes\\pfiles\\grid.nif";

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
		} else if (command == "convert-usd") {
			const Bytes text = ReadFile(request.value("path", ""));
			response["contentHash"] = "1234567890123456789";
			response["rootLayerText"] = std::string(text.begin(), text.end());
			response["dependencies"] = json::array();
			response["textureSearchRoots"] = json::array();
			response["diagnostics"] = json::array();
			response["timings"] = json::object();
		}
		std::cout << response.dump() << std::endl;
	}
	return 0;
}

br::import::ImportSettings Settings()
{
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false; // as SARP's preprocessor
	settings.sourceVersion = "pfiles:1";
	return settings;
}

// Imports the grid into an empty cache; the payload's path, or nothing.
fs::path MakePayload(Context& context)
{
	_putenv_s("SARP_CACHE_ROOT", (context.root / "cache").string().c_str()); // before anything resolves the cache root
	_putenv_s("ORGCLOD_CACHE_PACK", "0");
	br::TaskSchedulerManager::Config config;
	config.reserveRenderCpu = false;
	br::TaskSchedulerManager::GetInstance().Initialize(config);

	const fs::path source = context.root / "grid.nif";
	Bytes text;
	PutText(text, rev::UsdGrid(1.0f));
	WriteFile(source, text);
	const auto imported = NifLoader::PreprocessNifWithCacheKey(source.string(), kGamePath, Settings());
	if (!context.Control(imported.success && imported.submeshes == 1, "a NIF imports " + imported.failureReason)) return {};
	NifLoader::LoadTimingStats stats;
	const auto cached = NifLoader::TryLoadCachedImportedAsset(kGamePath, Settings(), &stats);
	const bool hit = cached && cached->meshes.size() == 1 && cached->parts.size() == 1 && !stats.cachePath.empty() && fs::is_regular_file(stats.cachePath);
	return context.Control(hit, "its payload is found again") ? stats.cachePath : fs::path{};
}

// Reads the payload with these bytes: whether there was an asset. A file that cannot be written ends the case with an exception.
bool Reads(const fs::path& payload, const Bytes& bytes)
{
	if (!WriteFile(payload, bytes)) throw std::runtime_error("(test setup) the payload cannot be replaced");
	return NifLoader::TryLoadCachedImportedAsset(kGamePath, Settings()).has_value();
}

void PreparePayload(Context& context)
{
	const fs::path payload = MakePayload(context);
	if (payload.empty()) return;
	const Bytes valid = ReadFile(payload);
	if (!context.Control(Reads(payload, valid), "the payload written back unchanged is read")) return;
	context.AddDamaged("NIF payload", valid, 64, [payload](const Bytes& bytes, const Damage& damage) -> std::string {
		return Reads(payload, bytes) && damage.type == Damage::Type::Truncate ? "an asset from a cut payload" : "";
	});
	// The fields of 8 bytes that look like small counts, each made larger than the file.
	for (std::size_t at = 64; at + 8 <= valid.size(); ++at) {
		const auto count = Peek<std::uint64_t>(valid, at);
		if (count == 0 || count > 4096 || !context.random.Chance(30)) continue;
		for (const std::uint64_t huge : { 60ull << 20, 90000ull }) {
			context.Add(Format("NIF payload (%zu bytes), the count at %zu = %llu", valid.size(), at, static_cast<unsigned long long>(huge)), valid.size(),
				[payload, valid, at, huge]() -> std::string {
					Bytes damaged = valid;
					Patch(damaged, at, huge);
					(void)Reads(payload, damaged);
					return {};
				});
		}
	}
}

// ---- A material on its own ----

void PrepareMaterial(Context& context)
{
	MaterialDescription description{};
	description.name = "pfiles material";
	description.diffuseColor = { 0.25f, 0.5f, 0.75f, 0.9f };
	description.alphaCutoff = 0.375f;
	description.textureClampMode = 2u;
	org::materials::skyrim::ShaderInputs shader{};
	const auto plain = Material::CreateShared(description, MaterialSourceFamily::Nif);
	const auto skyrim = Material::CreateSkyrimShared(description, MaterialSourceFamily::Nif, &shader);
	for (const auto& [what, material] : { std::pair("a described material", plain), std::pair("a Skyrim material", skyrim) }) {
		if (!context.Control(material != nullptr, std::string(what) + " is made")) return;
		const auto toBytes = [](const std::vector<std::byte>& in) { const auto* at = reinterpret_cast<const std::uint8_t*>(in.data()); return Bytes(at, at + in.size()); };
		const Bytes valid = toBytes(NifLoader::EncodeMaterial(*material));
		const auto again = NifLoader::DecodeMaterial(std::as_bytes(std::span(valid)), {}, false);
		const auto kindOf = [](const Material& of) { return of.GetGraphSource() ? std::optional(of.GetGraphSource()->kind) : std::nullopt; };
		if (!context.Control((kindOf(*material) == MaterialGraphSourceKind::Skyrim) == (material == skyrim), std::string(what) + " has the source it should")) return;
		const auto is = [&](const std::shared_ptr<Material>& decoded) {
			const MaterialDescription got = decoded->ToCacheDescription();
			return got.name == description.name && got.diffuseColor.y == 0.5f && got.alphaCutoff == 0.375f && got.textureClampMode == 2u &&
				kindOf(*decoded) == kindOf(*material);
		};
		if (!context.Control(again && is(again) && toBytes(NifLoader::EncodeMaterial(*again)) == valid, std::string(what) + " comes back whole")) return;
		context.AddDamaged(what, valid, 4, [](const Bytes& bytes, const Damage& damage) -> std::string {
			return NifLoader::DecodeMaterial(std::as_bytes(std::span(bytes)), {}, false) && damage.type == Damage::Type::Truncate ? "a material from cut bytes" : "";
		});
	}
}

// ---- A skeleton stored in the payload ----

// The grid has no skeleton. Its mesh record ends with no joint names, no joint sources, no inverse binds (three u64 zeros) and the
// storage kind 0; then come the part count 1, the part's name, a 4x4 matrix, the shape index, its mesh count 1 and mesh index 0.
std::vector<std::size_t> FindSkeletonKinds(const Bytes& bytes)
{
	std::vector<std::size_t> found;
	for (std::size_t kind = 24; kind + 17 < bytes.size(); ++kind) {
		if (bytes[kind] != 0 || Peek<std::uint64_t>(bytes, kind + 1) != 1) continue;
		if (std::any_of(bytes.begin() + (kind - 24), bytes.begin() + kind, [](std::uint8_t b) { return b != 0; })) continue;
		const auto name = Peek<std::uint64_t>(bytes, kind + 9);
		const std::size_t after = kind + 17 + static_cast<std::size_t>((std::min)(name, std::uint64_t(4096))) + 64 + 4;
		if (name > 4096 || after + 12 > bytes.size()) continue;
		if (Peek<std::uint64_t>(bytes, after) == 1 && Peek<std::uint32_t>(bytes, after + 8) == 0) found.push_back(kind);
	}
	return found;
}

Bytes WithSkeleton(const Bytes& valid, std::size_t kind, const std::vector<std::int32_t>& parents, std::size_t names, std::size_t binds)
{
	Bytes out(valid.begin(), valid.begin() + kind);
	Put(out, std::uint8_t(2)); // stored inline
	Put(out, std::uint64_t(names));
	for (std::size_t i = 0; i < names; ++i) {
		const std::string name = "joint" + std::to_string(i);
		Put(out, std::uint64_t(name.size()));
		PutText(out, name);
	}
	Put(out, std::uint64_t(parents.size()));
	for (const auto parent : parents) Put(out, parent);
	Put(out, std::uint64_t(binds));
	for (std::size_t i = 0; i < binds; ++i) for (int e = 0; e < 16; ++e) Put(out, e % 5 ? 0.0f : 1.0f);
	out.insert(out.end(), valid.begin() + kind + 1, valid.end());
	return out;
}

void PrepareSkeleton(Context& context)
{
	const fs::path payload = MakePayload(context);
	if (payload.empty()) return;
	const Bytes valid = ReadFile(payload);
	const auto kinds = FindSkeletonKinds(valid);
	if (!context.Control(kinds.size() == 1, Format("the skeleton's place in the payload is found once (found %zu)", kinds.size()))) return;
	const std::size_t kind = kinds.front();
	if (!context.Control(Reads(payload, WithSkeleton(valid, kind, { -1, 0, 1 }, 3, 3)), "a payload with a valid skeleton of 3 joints is read")) return;
	const auto add = [&](const std::string& what, std::vector<std::int32_t> parents, std::size_t names, std::size_t binds, bool refused = false) {
		const Bytes damaged = WithSkeleton(valid, kind, parents, names, binds);
		context.Add("a payload's skeleton with " + what, damaged.size(),
			[payload, damaged, refused]() -> std::string { return Reads(payload, damaged) && refused ? "an asset" : ""; });
	};
	// Far indices, so that what is written there is unmapped memory and not a neighbour's.
	add("a parent of 0x7FFFFFF0", { -1, 0, 0x7FFFFFF0 }, 3, 3, true);
	add("a parent of 0x40000000", { -1, 0x40000000, 0 }, 3, 3, true);
	add("two joints that are each other's parent", { -1, 2, 1 }, 3, 3);
	add("a joint that is its own parent", { -1, 1, 0 }, 3, 3);
	add("2 parents for 3 joints", { -1, 0 }, 3, 3);
	add("4 parents for 3 joints", { -1, 0, 1, 2 }, 3, 3);
	add("2 inverse binds for 3 joints", { -1, 0, 1 }, 3, 2);
}
}

int main(int argc, char** argv)
{
	if (argc > 1 && std::string_view(argv[1]) == "--stdio-json") return Serve();
	char* self = nullptr;
	if (_get_pgmptr(&self) != 0 || !self) return kBroken;
	_putenv_s("BRNIFLY_EXE", self);
	return Main("pfiles_nif_payload", {
		{ "payload", PreparePayload },
		{ "material", PrepareMaterial },
		{ "skeleton", PrepareSkeleton },
	}, 18.0);
}
