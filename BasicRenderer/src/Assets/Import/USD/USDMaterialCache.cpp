#include <BasicRenderer/Assets/Import/USDMaterialCache.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <sstream>
#include <system_error>

#include <spdlog/spdlog.h>

#include <BasicRenderer/Assets/Import/CLodCache.h>
#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Generated/UsdConverterFingerprint.h>

#include "Assets/Import/USD/USDMaterialConversion.h"
#include "Assets/Import/USD/USDMaterialNetwork.h"
#include "Assets/Import/USD/USDMaterialShaders.h"

namespace USDMaterialCache {
namespace {

constexpr std::uint32_t kMagic = 0x54414D55u; // UMAT
constexpr std::wstring_view kManifestFileName = L"usd_assembly_materials_v1.bin";

class Writer {
public:
	explicit Writer(const std::filesystem::path& path) : file(path, std::ios::binary | std::ios::trunc), stream(file) {}
	explicit Writer(std::ostream& out) : stream(out) {}
	void Bytes(const void* data, std::size_t size) { stream.write(static_cast<const char*>(data), static_cast<std::streamsize>(size)); }
	template <typename T> void Pod(const T& value) { stream.write(reinterpret_cast<const char*>(&value), sizeof(value)); }
	void String(const std::string& value) {
		const std::uint64_t size = value.size(); Pod(size);
		stream.write(value.data(), static_cast<std::streamsize>(value.size()));
	}
	template <typename T> void Vector(const std::vector<T>& values) {
		const std::uint64_t count = values.size(); Pod(count);
		if (!values.empty()) stream.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(sizeof(T) * values.size()));
	}
	bool Good() const { return stream.good(); }
	void Close() { file.close(); }
private:
	std::ofstream file;
	std::ostream& stream;
};

class Reader {
public:
	explicit Reader(const std::filesystem::path& path) : stream(path, std::ios::binary) {}
	bool Bytes(void* data, std::size_t size) { return static_cast<bool>(stream.read(static_cast<char*>(data), static_cast<std::streamsize>(size))); }
	template <typename T> bool Pod(T& value) { return static_cast<bool>(stream.read(reinterpret_cast<char*>(&value), sizeof(value))); }
	bool String(std::string& value) {
		std::uint64_t size = 0; if (!Pod(size) || size > (64ull << 20)) return false;
		value.resize(static_cast<std::size_t>(size));
		return size == 0 || static_cast<bool>(stream.read(value.data(), static_cast<std::streamsize>(size)));
	}
	template <typename T> bool Vector(std::vector<T>& values) {
		std::uint64_t count = 0; if (!Pod(count) || count > (1ull << 20)) return false;
		values.resize(static_cast<std::size_t>(count));
		return values.empty() || static_cast<bool>(stream.read(reinterpret_cast<char*>(values.data()), static_cast<std::streamsize>(sizeof(T) * values.size())));
	}
	explicit operator bool() const { return stream.good(); }
private:
	std::ifstream stream;
};

// Field by field: an unset factor's value and the bytes after a trailing bool are never initialized, and a manifest written
// from raw memory would differ between two imports of the same source.
void WriteFactor(Writer& out, const DefaultedOptional<float>& factor) {
	out.Pod(factor.DefaultValue()); out.Pod(factor.HasValue()); out.Pod(factor.Get());
}

bool ReadFactor(Reader& in, DefaultedOptional<float>& factor) {
	float defaultValue = 0.0f, value = 0.0f; std::uint8_t hasValue = 0;
	if (!in.Pod(defaultValue) || !in.Pod(hasValue) || !in.Pod(value)) return false;
	factor = hasValue != 0 ? DefaultedOptional<float>(defaultValue, value) : DefaultedOptional<float>(defaultValue);
	return true;
}

constexpr std::size_t kOpenPBRFloatBytes = offsetof(OpenPBRMaterialParameters, geometryThinWalled);

void WriteOpenPBR(Writer& out, const OpenPBRMaterialParameters& value) {
	out.Bytes(&value, kOpenPBRFloatBytes); out.Pod(value.geometryThinWalled);
}

bool ReadOpenPBR(Reader& in, OpenPBRMaterialParameters& value) {
	return in.Bytes(&value, kOpenPBRFloatBytes) && in.Pod(value.geometryThinWalled);
}

void WriteBinding(Writer& out, const TextureAndConstant& value) {
	WriteFactor(out, value.factor); out.Vector(value.channels); out.Pod(value.uvSetIndex); out.String(value.uvSetName); out.String(value.sourcePath); out.Pod(value.sourceColorSpace);
}

bool ReadBinding(Reader& in, TextureAndConstant& value) {
	value.texture.reset();
	return ReadFactor(in, value.factor) && in.Vector(value.channels) && in.Pod(value.uvSetIndex) && in.String(value.uvSetName) && in.String(value.sourcePath) && in.Pod(value.sourceColorSpace);
}

template <typename Fn> void ForBindings(MaterialDescription& value, Fn&& fn) {
	fn(value.baseColor); fn(value.metallic); fn(value.roughness); fn(value.emissive); fn(value.opacity); fn(value.aoMap); fn(value.heightMap); fn(value.normal);
	fn(value.openPBRTextures.coatColor); fn(value.openPBRTextures.coatWeight); fn(value.openPBRTextures.coatRoughness);
	fn(value.openPBRTextures.fuzzColor); fn(value.openPBRTextures.fuzzWeight); fn(value.openPBRTextures.fuzzRoughness);
	for (auto& additional : value.additionalTextures) fn(additional.binding);
	fn(value.skyrimTextures.softLight); fn(value.skyrimTextures.environmentMask); // version 18
	fn(value.skyrimTextures.innerLayer); fn(value.skyrimTextures.backlight);       // version 19
}

void WriteMaterial(Writer& out, MaterialDescription value) {
	ForBindings(value, [](TextureAndConstant& binding) { binding.texture.reset(); });
	out.Pod(value.materialModel); out.String(value.name); out.Pod(value.diffuseColor); out.Pod(value.emissiveColor);
	out.Pod(value.alphaCutoff); out.Pod(value.heightMapScale); out.Pod(value.geometricDisplacementMin); out.Pod(value.geometricDisplacementMax);
	out.Pod(value.negateNormals); out.Pod(value.invertNormalGreen); out.Pod(value.forceDoubleSided); out.Pod(value.enableGeometricDisplacement);
	out.Pod(value.geometricDisplacementOptIn); out.Pod(value.brniflyVertexAlpha); out.Pod(value.brniflyZBufferWrite); out.Pod(value.brniflyDecal);
	out.Pod(value.brniflyDynamicDecal); out.Pod(value.brniflyModelSpaceNormals); out.Pod(value.heightMapFromBaseColorAlpha);
	out.Pod(value.textureClampMode);
	out.Pod(value.objectSurfaceSamplingMode); out.Pod(value.objectSurfaceUseTriplanarProjection); out.Pod(value.objectSurfaceUseTripleTapStochastic);
	out.Pod(value.objectSurfaceTexelDensity); out.String(value.staticTextureOverrideSourceName); out.Pod(value.forceVoxelMaterial); out.Pod(value.blendState);
	// Version 9: the program textures' roles precede the bindings, so the reader can size them (P3.3).
	out.Pod(static_cast<std::uint32_t>(value.additionalTextures.size()));
	for (const auto& additional : value.additionalTextures) { out.Pod(additional.role); out.Pod(additional.color); }
	ForBindings(value, [&](TextureAndConstant& binding) { WriteBinding(out, binding); });
	WriteOpenPBR(out, value.openPBR); out.Pod(value.glintEnabled); out.Pod(value.glint); out.Pod(value.uvTransform);
	// Version 8: the source fields material lowering reads (docs/material/Slab_Implementation_Plan.md P3.6), so a manifest
	// replay lowers to the same slab program as a fresh import.
	out.Pod(value.sourceMaterialIdentity); out.Pod(value.semanticFamily); out.Pod(value.surfaceFlags); out.Pod(value.diagnosticReason);
	out.Pod(value.resolvedSpecularF0); out.Pod(value.legacySpecularColor); out.Pod(value.legacySpecularStrength); out.Pod(value.sourceGlossiness);
	out.Pod(value.glossToRoughnessConvention);
	// Version 12: the source family and the registered closure kind (P5b.5).
	out.Pod(value.sourceFamily); out.String(value.extensionKind.name); out.Vector(value.extensionKind.parameters);
}

bool ReadMaterial(Reader& in, MaterialDescription& value) {
	if (!in.Pod(value.materialModel) || !in.String(value.name) || !in.Pod(value.diffuseColor) || !in.Pod(value.emissiveColor) ||
		!in.Pod(value.alphaCutoff) || !in.Pod(value.heightMapScale) || !in.Pod(value.geometricDisplacementMin) || !in.Pod(value.geometricDisplacementMax) ||
		!in.Pod(value.negateNormals) || !in.Pod(value.invertNormalGreen) || !in.Pod(value.forceDoubleSided) || !in.Pod(value.enableGeometricDisplacement) ||
		!in.Pod(value.geometricDisplacementOptIn) || !in.Pod(value.brniflyVertexAlpha) || !in.Pod(value.brniflyZBufferWrite) || !in.Pod(value.brniflyDecal) ||
		!in.Pod(value.brniflyDynamicDecal) || !in.Pod(value.brniflyModelSpaceNormals) || !in.Pod(value.heightMapFromBaseColorAlpha) ||
		!in.Pod(value.textureClampMode) || value.textureClampMode > 3u ||
		!in.Pod(value.objectSurfaceSamplingMode) || !in.Pod(value.objectSurfaceUseTriplanarProjection) || !in.Pod(value.objectSurfaceUseTripleTapStochastic) ||
		!in.Pod(value.objectSurfaceTexelDensity) || !in.String(value.staticTextureOverrideSourceName) || !in.Pod(value.forceVoxelMaterial) || !in.Pod(value.blendState)) return false;
	std::uint32_t additionalCount = 0;
	if (!in.Pod(additionalCount) || additionalCount > 32u) return false;
	value.additionalTextures.assign(additionalCount, {});
	for (auto& additional : value.additionalTextures) {
		if (!in.Pod(additional.role) || !in.Pod(additional.color)) return false;
	}
	bool ok = true; ForBindings(value, [&](TextureAndConstant& binding) { ok = ok && ReadBinding(in, binding); });
	return ok && ReadOpenPBR(in, value.openPBR) && in.Pod(value.glintEnabled) && in.Pod(value.glint) && in.Pod(value.uvTransform) &&
		in.Pod(value.sourceMaterialIdentity) && in.Pod(value.semanticFamily) && in.Pod(value.surfaceFlags) && in.Pod(value.diagnosticReason) &&
		in.Pod(value.resolvedSpecularF0) && in.Pod(value.legacySpecularColor) && in.Pod(value.legacySpecularStrength) && in.Pod(value.sourceGlossiness) &&
		in.Pod(value.glossToRoughnessConvention) && in.Pod(value.sourceFamily) && in.String(value.extensionKind.name) &&
		in.Vector(value.extensionKind.parameters) && value.extensionKind.parameters.size() <= 64u;
}

// The source (version 13): its kind, then the network (name, type, interface inputs, outputs, nodes) and its shader node, or
// the document and material.
void WriteInput(Writer& out, const org::materials::graph::ProceduralInput& in) {
	out.String(in.name); out.String(in.type); out.Pod(in.hasValue); out.Vector(in.value); out.String(in.text); out.Pod(in.node);
	out.String(in.output); out.String(in.interfaceName); out.String(in.colorspace);
}

bool ReadInput(Reader& in, org::materials::graph::ProceduralInput& value) {
	return in.String(value.name) && in.String(value.type) && in.Pod(value.hasValue) && in.Vector(value.value) && value.value.size() <= 16u &&
		in.String(value.text) && in.Pod(value.node) && in.String(value.output) && in.String(value.interfaceName) && in.String(value.colorspace);
}

void WriteSource(Writer& out, const MaterialGraphSource& source) {
	out.Pod(source.kind);
	if (source.kind == MaterialGraphSourceKind::Skyrim) { // version 17
		std::string bytes;
		org::materials::skyrim::WriteSkyrimMaterialArguments(source.skyrim, bytes);
		out.String(bytes);
		return;
	}
	const org::materials::graph::ProceduralGraph& g = source.network;
	out.String(g.name); out.String(g.type);
	out.Pod(static_cast<std::uint32_t>(g.inputs.size()));
	for (const auto& input : g.inputs) WriteInput(out, input);
	out.Pod(static_cast<std::uint32_t>(g.outputs.size()));
	for (const auto& output : g.outputs) {
		out.String(output.name); out.String(output.type); out.Pod(output.node); out.String(output.output); out.String(output.interfaceName);
	}
	out.Pod(static_cast<std::uint32_t>(g.nodes.size()));
	for (const auto& node : g.nodes) {
		out.String(node.name); out.String(node.nodetype); out.String(node.type); out.String(node.nodedef);
		out.Pod(static_cast<std::uint32_t>(node.inputs.size()));
		for (const auto& input : node.inputs) WriteInput(out, input);
		out.Pod(static_cast<std::uint32_t>(node.outputs.size()));
		for (const auto& [name, type] : node.outputs) { out.String(name); out.String(type); }
	}
	out.Pod(source.shaderNode); out.String(source.document); out.String(source.documentMaterial);
	out.Pod(source.twoSided); // version 16
	out.Pod(source.displacement); // version 23
}

bool ReadSource(Reader& in, MaterialGraphSource& source) {
	constexpr std::uint32_t kMaxItems = 1u << 16;
	if (!in.Pod(source.kind)) return false;
	if (source.kind == MaterialGraphSourceKind::Skyrim) {
		std::string bytes;
		return in.String(bytes) && org::materials::skyrim::ReadSkyrimMaterialArguments(bytes, source.skyrim);
	}
	if (source.kind != MaterialGraphSourceKind::Network && source.kind != MaterialGraphSourceKind::Document) return false;
	org::materials::graph::ProceduralGraph& g = source.network;
	std::uint32_t count = 0;
	if (!in.String(g.name) || !in.String(g.type) || !in.Pod(count) || count > kMaxItems) return false;
	g.inputs.resize(count);
	for (auto& input : g.inputs) if (!ReadInput(in, input)) return false;
	if (!in.Pod(count) || count > kMaxItems) return false;
	g.outputs.resize(count);
	for (auto& output : g.outputs) {
		if (!in.String(output.name) || !in.String(output.type) || !in.Pod(output.node) || !in.String(output.output) || !in.String(output.interfaceName)) return false;
	}
	if (!in.Pod(count) || count > kMaxItems) return false;
	g.nodes.resize(count);
	for (auto& node : g.nodes) {
		std::uint32_t n = 0;
		if (!in.String(node.name) || !in.String(node.nodetype) || !in.String(node.type) || !in.String(node.nodedef) || !in.Pod(n) || n > kMaxItems) return false;
		node.inputs.resize(n);
		for (auto& input : node.inputs) if (!ReadInput(in, input)) return false;
		if (!in.Pod(n) || n > kMaxItems) return false;
		node.outputs.resize(n);
		for (auto& [name, type] : node.outputs) if (!in.String(name) || !in.String(type)) return false;
	}
	return in.Pod(source.shaderNode) && in.String(source.document) && in.String(source.documentMaterial) && in.Pod(source.twoSided) &&
		in.Pod(source.displacement);
}

// A source's identifier as the manifest keys it: backslashes and lower case, so a path spelled two ways names one manifest
// (demo-preprocess imports by ImportedAssetLibrary::MakeAssetKey, lower case with slashes; the demo by the path as given).
// SARP's keys are MakeAssetKey's already, so their manifests do not move.
std::string CanonicalSourceIdentifier(std::string sourceIdentifier) {
	std::replace(sourceIdentifier.begin(), sourceIdentifier.end(), '/', '\\');
	std::transform(sourceIdentifier.begin(), sourceIdentifier.end(), sourceIdentifier.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return sourceIdentifier;
}

// BR_TEST_REYES_ANY_HEIGHT changes what an import resolves (Material.h): a launch with it keeps its own manifest, as its CLod
// identities do, so demo-preprocess's (without it) is not read by the displacement scenarios.
std::filesystem::path ManifestPath(const std::string& sourceIdentifier) {
	return org::clod::CLodCache::GetCacheFilePathForSource(std::wstring(kManifestFileName),
		CanonicalSourceIdentifier(sourceIdentifier) + TestReyesAnyHeightIdentitySuffix());
}

// The source file's last write time (version 15): an edited source must be imported again, as its texture's colour space
// or its network may have changed. The identifier up to its first '#' (a key's suffixes); 0 when that names no file.
std::int64_t SourceWriteTime(const std::string& sourceIdentifier) {
	const std::filesystem::path file(sourceIdentifier.substr(0, sourceIdentifier.find('#')));
	std::error_code ec;
	if (file.empty() || !std::filesystem::is_regular_file(file, ec)) return 0;
	const auto time = std::filesystem::last_write_time(file, ec);
	return ec ? 0 : static_cast<std::int64_t>(time.time_since_epoch().count());
}

} // namespace

MaterialDescription ExtractMaterialDescription(const pxr::UsdShadeMaterial& material) {
	if (!material) return {};
	// As the importer reads it (ProcessMaterial, ReadUsdMaterialSource), without loading a texture. BRNifly's preview surfaces
	// state nothing but a constant opacity beside their metadata, which this reads too.
	MaterialDescription result = USDLoader::ParseUsdShadeMaterial(material, {}, material.GetPrim().GetStage(), false, false);
	if (result.name.empty()) result.name = material.GetPrim().GetName().GetString();
	if (const auto source = USDLoader::ReadMaterialNetwork(material); source && source->displacement) {
		if (const auto displacement = USDLoader::ReadMaterialNetworkDisplacement(material)) {
			USDLoader::ApplyMaterialNetworkDisplacement(*displacement, result);
		}
	}
	USDLoader::ApplyTestReyesAnyHeight(result);
	return result;
}

std::optional<MaterialGraphSource> ExtractMaterialGraphSource(const pxr::UsdShadeMaterial& material) {
	std::optional<MaterialGraphSource> source = USDLoader::ReadMaterialNetwork(material);
	// The headless extractor's meshes carry "st" as their one texture set (USDGeometryExtractor's requiredUvSetNamesFor).
	if (source && source->kind == MaterialGraphSourceKind::Network) USDLoader::BindNetworkUvSets(source->network, { "st" });
	return source;
}

AssemblyMaterialEntry DescribeMaterial(const Material& material) {
	AssemblyMaterialEntry entry{ .material = material.ToCacheDescription() };
	// The source a network or document material's program is built from.
	if (const auto source = material.GetGraphSource(); source && source->kind != MaterialGraphSourceKind::Gltf) {
		entry.source = *source;
		entry.source->row.reset();
		entry.source->textures.clear();
	}
	return entry;
}

std::string MaterialContent(AssemblyMaterialEntry entry) {
	entry.material.name.clear();
	// Names the shape a Skyrim texture set replaces.
	if (!entry.source || entry.source->kind != MaterialGraphSourceKind::Skyrim) entry.material.staticTextureOverrideSourceName.clear();
	std::ostringstream bytes(std::ios::binary);
	Writer out(bytes);
	WriteMaterial(out, entry.material);
	out.Pod(static_cast<std::uint8_t>(entry.source ? 1u : 0u));
	if (entry.source) WriteSource(out, *entry.source);
	return std::move(bytes).str();
}

bool SaveAssemblyMaterialManifest(const std::string& sourceIdentifier, const AssemblyEntry& entry,
	const std::vector<org::clod::CLodCacheLoader::SourceFile>& sourceFiles) {
	const auto path = ManifestPath(sourceIdentifier);
	const std::string canonicalSourceIdentifier = CanonicalSourceIdentifier(sourceIdentifier);
	std::error_code ec; std::filesystem::create_directories(path.parent_path(), ec);
	const auto temp = path.string() + ".tmp";
	Writer out(temp); out.Pod(kMagic); out.Pod(kManifestVersion); out.Pod(br::generated::kUsdConverterFingerprint);
	out.String(canonicalSourceIdentifier);
	out.Pod(SourceWriteTime(sourceIdentifier));
	out.Pod(static_cast<std::uint64_t>(sourceFiles.size()));
	for (const auto& file : sourceFiles) { out.String(file.path); out.Pod(file.size); out.Pod(file.writeTime); }
	out.String(entry.identity.sourceIdentifier); out.String(entry.identity.primPath); out.String(entry.identity.subsetName);
	out.Pod(entry.identity.doubleSidedVoxelSourceNormals);
	out.Pod(static_cast<std::uint64_t>(entry.palette.size()));
	for (const auto& [material, source] : entry.palette) {
		spdlog::info(
			"USD cached assembly material: name='{}' baseColor=({}, {}, {}, {}) albedo='{}'.",
			material.name, material.diffuseColor.x, material.diffuseColor.y, material.diffuseColor.z, material.diffuseColor.w, material.baseColor.sourcePath);
		WriteMaterial(out, material);
		out.Pod(static_cast<std::uint8_t>(source ? 1u : 0u));
		if (source) WriteSource(out, *source);
	}
	if (!out.Good()) return false;
	out.Close();
	std::filesystem::rename(temp, path, ec);
	if (ec) { std::filesystem::remove(path, ec); ec.clear(); std::filesystem::rename(temp, path, ec); }
	return !ec;
}

std::optional<AssemblyEntry> LoadAssemblyMaterialManifest(const std::string& sourceIdentifier) {
	Reader in(ManifestPath(sourceIdentifier)); if (!in) return std::nullopt;
	std::uint32_t magic = 0, version = 0; std::string storedSource; std::uint64_t fingerprint = 0;
	std::int64_t writeTime = 0;
	if (!in.Pod(magic) || !in.Pod(version) || magic != kMagic || version != kManifestVersion || !in.Pod(fingerprint) ||
		fingerprint != br::generated::kUsdConverterFingerprint || !in.String(storedSource) ||
		CanonicalSourceIdentifier(std::move(storedSource)) != CanonicalSourceIdentifier(sourceIdentifier) || !in.Pod(writeTime) ||
		writeTime != SourceWriteTime(sourceIdentifier)) return std::nullopt;
	std::uint64_t fileCount = 0;
	if (!in.Pod(fileCount)) return std::nullopt;
	for (std::uint64_t i = 0; i < fileCount; ++i) {
		org::clod::CLodCacheLoader::SourceFile file;
		if (!in.String(file.path) || !in.Pod(file.size) || !in.Pod(file.writeTime) ||
			!org::clod::CLodCacheLoader::AreSourceFilesCurrent({ &file, 1u })) return std::nullopt;
	}
	AssemblyEntry entry;
	std::uint64_t slots = 0;
	if (!in.String(entry.identity.sourceIdentifier) || !in.String(entry.identity.primPath) || !in.String(entry.identity.subsetName) ||
		!in.Pod(entry.identity.doubleSidedVoxelSourceNormals) || !in.Pod(slots) || slots == 0u || slots > 0xFFFFu) return std::nullopt;
	for (std::uint64_t slot = 0; slot < slots; ++slot) {
		AssemblyMaterialEntry& material = entry.palette.emplace_back();
		std::uint8_t hasSource = 0;
		if (!ReadMaterial(in, material.material) || !in.Pod(hasSource) || hasSource > 1u) return std::nullopt;
		if (hasSource && !ReadSource(in, material.source.emplace())) return std::nullopt;
	}
	return entry;
}

} // namespace USDMaterialCache
