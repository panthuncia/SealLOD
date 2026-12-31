#include <BasicRenderer/Assets/Import/GlTFGeometryExtractor.h>

#include "Assets/Import/GlTF/GlTFAccessorRange.h"
#include "Assets/Import/GlTF/GlTFUri.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <iterator>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <deque>
#include <mutex>
#include <new>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <map>
#include <vector>

#include <windows.h>
#include <psapi.h>

#include <DirectXMath.h>
#include <meshoptimizer.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include "BasicRenderer/Assets/Geometry/VertexLayout.h"
#include <BasicRenderer/Scene/VertexFlags.h>
#include <BasicRenderer/Assets/DefaultCLodSettings.h>
#include <BasicRenderer/Assets/CachePaths.h>
#include <BasicRenderer/Assets/ClusterLODTextureColor.h>
#include <BasicRenderer/Assets/ClusterLODTextureDecode.h>
#include "Assets/Import/AlphaCoverage.h"
#include "ThirdParty/stb/stb_image.h"

using nlohmann::json;
using namespace DirectX;

namespace {

constexpr uint32_t kMaxSkinInfluences = 8u;

struct PackedSkinningInfluences
{
	XMUINT4 joints0{ 0, 0, 0, 0 };
	XMUINT4 joints1{ 0, 0, 0, 0 };
	XMFLOAT4 weights0{ 0, 0, 0, 0 };
	XMFLOAT4 weights1{ 0, 0, 0, 0 };
};

// Internal types

struct GLBHeader {
	uint32_t magic = 0;
	uint32_t version = 0;
	uint32_t length = 0;
};

struct GLBChunkSpan {
	uint32_t type = 0;
	uint32_t length = 0;
	uint64_t dataOffset = 0;
};

struct BufferViewInfo {
	size_t bufferIndex = 0;
	size_t byteOffset = 0;
	size_t byteLength = 0;
	size_t byteStride = 0;
};

struct AccessorInfo {
	size_t bufferViewIndex = 0;
	size_t byteOffset = 0;
	size_t count = 0;
	int componentType = 0;
	std::string type;
	bool normalized = false;
};

enum class BufferBacking {
	FileSpan,
	DataUri,
	Fallback, // URI-less buffer used by EXT_meshopt_compression; not directly readable
};

struct BufferSource {
	BufferBacking backing = BufferBacking::FileSpan;
	std::filesystem::path filePath;
	uint64_t fileOffset = 0;
	uint64_t fileLength = 0;
	std::string dataUri;

	// No more bytes than this can be read from it.
	uint64_t StoredBytes() const {
		return backing == BufferBacking::FileSpan ? fileLength : backing == BufferBacking::DataUri ? dataUri.size() : 0u;
	}
};

struct ParsedDocument {
	json gltf;
	std::vector<BufferSource> buffers;
	bool hasMeshoptCompression = false;

	// Cache of decompressed bufferView data for EXT_meshopt_compression.
	// Keyed by bufferView index. Protected by mutex for parallel access.
	struct DecodedView {
		std::unique_ptr<uint8_t[]> bytes;
		size_t size = 0;
	};
	std::unordered_map<size_t, DecodedView> decompressedBufferViews;
	std::unique_ptr<std::mutex> decompressedViewsMutex = std::make_unique<std::mutex>();
	// Primitives still to run that read each compressed bufferView; a view is released when its count reaches zero, so a
	// scene's decompressed geometry is never all held at once.
	std::unordered_map<size_t, size_t> pendingViewUsers;
	// Primitives building now that read each view. A view nobody is reading but that later primitives still need is kept
	// only while the idle decoded bytes fit kIdleDecodedViewBytes (oldest evicted first) and is decoded again when needed:
	// primitives run largest first, so views shared across sizes otherwise stayed resident for most of the run (Zorah
	// decodes to 59 GiB).
	std::unordered_map<size_t, size_t> activeViewUsers;
	std::map<uint64_t, size_t> idleViews;              // idle sequence -> view
	std::unordered_map<size_t, uint64_t> idleSequence; // view -> idle sequence
	uint64_t nextIdleSequence = 0;
	uint64_t idleViewBytes = 0;

	// The file's CLod cache identity: its name and a hash of its JSON and its buffers' content.
	std::string sourceIdentifier;
	// Where it was read from (stage 6: material images are read from it when the colour-weighted texture term is on).
	std::filesystem::path sourcePath;
};

uint64_t HashBytes(uint64_t hash, const void* data, size_t size) {
	const auto* bytes = static_cast<const uint8_t*>(data);
	for (size_t i = 0; i < size; ++i) {
		hash ^= bytes[i];
		hash *= 1099511628211ull;
	}
	return hash;
}

constexpr uint64_t kFnvOffsetBasis = 1469598103934665603ull;

// Constants

constexpr uint32_t kGlbMagic = 0x46546C67;
constexpr uint32_t kJsonChunkType = 0x4E4F534A;
constexpr uint32_t kBinChunkType = 0x004E4942;
constexpr int kTrianglesMode = 4;

// File helpers

uint64_t GetFileSize(const std::filesystem::path& path) {
	std::error_code ec;
	const auto size = std::filesystem::file_size(path, ec);
	if (ec) {
		throw std::runtime_error("Failed to query file size: " + path.string());
	}
	return static_cast<uint64_t>(size);
}

template <typename Allocate>
void ReadFileRangeInto(const std::filesystem::path& path, uint64_t offset, uint64_t size, Allocate&& allocate) {
	const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		throw std::runtime_error("Failed to open file: " + path.string());
	}
	struct Closer { HANDLE h; ~Closer() { CloseHandle(h); } } closer{ file };
	LARGE_INTEGER fileSize{};
	if (!GetFileSizeEx(file, &fileSize) || offset > static_cast<uint64_t>(fileSize.QuadPart) ||
		size > static_cast<uint64_t>(fileSize.QuadPart) - offset) {
		throw std::runtime_error("Read range out of file bounds: " + path.string());
	}
	uint8_t* destination = allocate(static_cast<size_t>(size));
	uint64_t done = 0;
	while (done < size) {
		const DWORD request = static_cast<DWORD>((std::min)(size - done, uint64_t{ 1 } << 30));
		OVERLAPPED position{};
		position.Offset = static_cast<DWORD>(offset + done);
		position.OffsetHigh = static_cast<DWORD>((offset + done) >> 32);
		DWORD read = 0;
		if (!ReadFile(file, destination + done, request, &read, &position) || read == 0) {
			throw std::runtime_error("Failed to read file range: " + path.string());
		}
		done += read;
	}
}

// Reads on the calling thread with one positional read. Handing the read to the blocking-I/O pool and waiting gained
// nothing (the caller blocked either way) and left the caller's worker core idle while the pool queued it.
std::vector<uint8_t> ReadFileRange(const std::filesystem::path& path, uint64_t offset, uint64_t size) {
	std::vector<uint8_t> out;
	ReadFileRangeInto(path, offset, size, [&](size_t bytes) { out.resize(bytes); return out.data(); });
	return out;
}

uint32_t ReadU32LE(const std::filesystem::path& path, uint64_t offset) {
	auto bytes = ReadFileRange(path, offset, sizeof(uint32_t));
	uint32_t value = 0;
	std::memcpy(&value, bytes.data(), sizeof(uint32_t));
	return value;
}

// GLB parsing

GLBHeader ReadGLBHeader(const std::filesystem::path& path) {
	auto bytes = ReadFileRange(path, 0, 12);
	GLBHeader header;
	std::memcpy(&header.magic, bytes.data(), sizeof(uint32_t));
	std::memcpy(&header.version, bytes.data() + 4, sizeof(uint32_t));
	std::memcpy(&header.length, bytes.data() + 8, sizeof(uint32_t));

	if (header.magic != kGlbMagic) {
		throw std::runtime_error("Invalid GLB magic for: " + path.string());
	}
	if (header.version != 2) {
		throw std::runtime_error("Unsupported GLB version for: " + path.string());
	}

	return header;
}

std::vector<GLBChunkSpan> ReadGLBChunkSpans(const std::filesystem::path& path, uint64_t fileSize) {
	std::vector<GLBChunkSpan> chunks;
	uint64_t offset = 12;

	while (offset < fileSize) {
		if (offset + 8 > fileSize) {
			throw std::runtime_error("Invalid GLB chunk header range");
		}

		const uint32_t chunkLength = ReadU32LE(path, offset);
		const uint32_t chunkType = ReadU32LE(path, offset + 4);
		offset += 8;

		if (offset + chunkLength > fileSize) {
			throw std::runtime_error("Invalid GLB chunk length");
		}

		GLBChunkSpan chunk;
		chunk.type = chunkType;
		chunk.length = chunkLength;
		chunk.dataOffset = offset;
		chunks.push_back(chunk);

		offset += chunkLength;
	}

	return chunks;
}

// Base64 / data URI

int Base64CharToValue(unsigned char c) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+') return 62;
	if (c == '/') return 63;
	if (c == '=') return -2;
	return -1;
}

std::vector<uint8_t> DecodeBase64(const std::string& encoded) {
	std::vector<uint8_t> decoded;
	decoded.reserve((encoded.size() * 3) / 4);

	int val = 0;
	int valb = -8;

	for (unsigned char c : encoded) {
		if (std::isspace(c) != 0) {
			continue;
		}

		int d = Base64CharToValue(c);
		if (d == -1) {
			throw std::runtime_error("Invalid base64 data");
		}
		if (d == -2) {
			break;
		}

		val = (val << 6) + d;
		valb += 6;
		if (valb >= 0) {
			decoded.push_back(static_cast<uint8_t>((val >> valb) & 0xFF));
			valb -= 8;
		}
	}

	return decoded;
}

std::vector<uint8_t> DecodeDataUri(const std::string& uri) {
	const auto commaPos = uri.find(',');
	if (commaPos == std::string::npos) {
		throw std::runtime_error("Invalid data URI");
	}

	const std::string metadata = uri.substr(0, commaPos);
	const std::string payload = uri.substr(commaPos + 1);

	if (metadata.find(";base64") == std::string::npos) {
		throw std::runtime_error("Only base64 data URIs are supported");
	}

	return DecodeBase64(payload);
}

// Accessor helpers

size_t NumComponentsForType(const std::string& type) {
	if (type == "SCALAR") return 1;
	if (type == "VEC2") return 2;
	if (type == "VEC3") return 3;
	if (type == "VEC4") return 4;
	if (type == "MAT2") return 4;
	if (type == "MAT3") return 9;
	if (type == "MAT4") return 16;
	throw std::runtime_error("Unsupported accessor type: " + type);
}

size_t BytesPerComponent(int componentType) {
	switch (componentType) {
	case 5120:
	case 5121:
		return 1;
	case 5122:
	case 5123:
		return 2;
	case 5125:
	case 5126:
		return 4;
	default:
		throw std::runtime_error("Unsupported component type");
	}
}

AccessorInfo GetAccessorInfo(const json& gltf, size_t accessorIndex) {
	const auto& accessors = gltf.at("accessors");
	if (accessorIndex >= accessors.size()) {
		throw std::runtime_error("Accessor index out of range");
	}

	const auto& accessor = accessors[accessorIndex];
	if (!accessor.contains("bufferView")) {
		throw std::runtime_error("Sparse accessors are not yet supported");
	}

	AccessorInfo info;
	info.bufferViewIndex = accessor.at("bufferView").get<size_t>();
	info.byteOffset = accessor.value<size_t>("byteOffset", static_cast<size_t>(0));
	info.count = accessor.at("count").get<size_t>();
	info.componentType = accessor.at("componentType").get<int>();
	info.type = accessor.at("type").get<std::string>();
	info.normalized = accessor.value<bool>("normalized", false);
	return info;
}

// A primitive's named attribute sets beyond its UV sets (OP8.3; Materials_Overhaul_Plan.md §11.4 Q2 (c)): the glTF 2.0
// application-specific attributes (names beginning with an underscore) of one or two components. "_example.mask" becomes the
// set "example.mask", stored after the TEXCOORD sets, in name order. Attributes of other shapes are not read. Set 0 is the
// material UV set, so a primitive without TEXCOORD sets has a zero one before them, as a missing TEXCOORD_0 below TEXCOORD_1 is.
struct NamedAttributeSet {
	std::string name;
	size_t accessor = 0;
	uint32_t components = 0;
};
std::vector<NamedAttributeSet> NamedAttributeSets(const json& gltf, const json& attributes) {
	std::vector<NamedAttributeSet> sets;
	if (!gltf.contains("accessors")) return sets;
	const auto& accessors = gltf["accessors"];
	for (auto it = attributes.begin(); it != attributes.end(); ++it) {
		const std::string& key = it.key();
		if (key.size() < 2 || key[0] != '_' || !it.value().is_number_unsigned()) continue;
		const size_t accessor = it.value().get<size_t>();
		if (accessor >= accessors.size()) continue;
		const std::string type = accessors[accessor].value("type", std::string());
		if (type != "SCALAR" && type != "VEC2") continue;
		sets.push_back({ key.substr(1), accessor, type == "SCALAR" ? 1u : 2u });
	}
	return sets;
}

BufferViewInfo GetBufferViewInfo(const json& gltf, size_t bufferViewIndex) {
	const auto& bufferViews = gltf.at("bufferViews");
	if (bufferViewIndex >= bufferViews.size()) {
		throw std::runtime_error("BufferView index out of range");
	}

	const auto& bufferView = bufferViews[bufferViewIndex];
	BufferViewInfo info;
	info.bufferIndex = bufferView.at("buffer").get<size_t>();
	info.byteOffset = bufferView.value<size_t>("byteOffset", static_cast<size_t>(0));
	info.byteLength = bufferView.at("byteLength").get<size_t>();
	info.byteStride = bufferView.value<size_t>("byteStride", static_cast<size_t>(0));
	return info;
}

template <typename T>
T ReadTyped(const std::vector<uint8_t>& buffer, size_t byteOffset) {
	if (byteOffset > buffer.size() || sizeof(T) > buffer.size() - byteOffset) {
		throw std::runtime_error("Buffer read out of bounds");
	}

	T value{};
	std::memcpy(&value, buffer.data() + byteOffset, sizeof(T));
	return value;
}

double ReadComponentAsDouble(const std::vector<uint8_t>& source, int componentType, size_t byteOffset, bool normalized = false) {
	switch (componentType) {
	case 5120: {
		const int8_t value = ReadTyped<int8_t>(source, byteOffset);
		if (!normalized) {
			return static_cast<double>(value);
		}
		return std::max(static_cast<double>(value) / 127.0, -1.0);
	}
	case 5121: {
		const uint8_t value = ReadTyped<uint8_t>(source, byteOffset);
		if (!normalized) {
			return static_cast<double>(value);
		}
		return static_cast<double>(value) / 255.0;
	}
	case 5122: {
		const int16_t value = ReadTyped<int16_t>(source, byteOffset);
		if (!normalized) {
			return static_cast<double>(value);
		}
		return std::max(static_cast<double>(value) / 32767.0, -1.0);
	}
	case 5123: {
		const uint16_t value = ReadTyped<uint16_t>(source, byteOffset);
		if (!normalized) {
			return static_cast<double>(value);
		}
		return static_cast<double>(value) / 65535.0;
	}
	case 5125: return static_cast<double>(ReadTyped<uint32_t>(source, byteOffset));
	case 5126: return static_cast<double>(ReadTyped<float>(source, byteOffset));
	default:
		throw std::runtime_error("Unsupported accessor component type");
	}
}

// Buffer reading

std::vector<uint8_t> ReadFromSource(const BufferSource& source, uint64_t offset, uint64_t size) {
	if (source.backing == BufferBacking::Fallback) {
		throw std::runtime_error(
			"Attempted to read from a fallback buffer (no URI). "
			"This buffer is only used by EXT_meshopt_compression and should not be read directly.");
	}

	if (source.backing == BufferBacking::DataUri) {
		const auto bytes = DecodeDataUri(source.dataUri);
		if (offset > bytes.size() || size > bytes.size() - offset) {
			throw std::runtime_error("Data URI range out of bounds");
		}

		std::vector<uint8_t> slice(static_cast<size_t>(size));
		if (size > 0) {
			std::memcpy(slice.data(), bytes.data() + offset, static_cast<size_t>(size));
		}
		return slice;
	}

	if (offset > source.fileLength || size > source.fileLength - offset) {
		throw std::runtime_error("Buffer source range out of bounds: " + source.filePath.string());
	}

	return ReadFileRange(source.filePath, source.fileOffset + offset, size);
}

// EXT_meshopt_compression: check if a bufferView is meshopt-compressed.
bool IsMeshoptCompressedView(const json& gltf, size_t bufferViewIndex) {
	const auto& bvArray = gltf.at("bufferViews");
	if (bufferViewIndex >= bvArray.size()) return false;
	const auto& bv = bvArray[bufferViewIndex];
	return bv.contains("extensions") &&
	       bv["extensions"].contains("EXT_meshopt_compression");
}

// EXT_meshopt_compression: a bufferView's compressed data, with everything the decoder and its filters take for granted checked.
struct MeshoptView {
	size_t bufferIndex = 0;
	size_t byteOffset = 0;
	size_t byteLength = 0;
	size_t count = 0;
	size_t stride = 0;
	std::string mode;
	std::string filter;
};

MeshoptView GetMeshoptView(const ParsedDocument& doc, size_t bufferViewIndex) {
	const auto& ext = doc.gltf.at("bufferViews").at(bufferViewIndex).at("extensions").at("EXT_meshopt_compression");
	MeshoptView view;
	view.bufferIndex = ext.at("buffer").get<size_t>();
	view.byteOffset = ext.value<size_t>("byteOffset", static_cast<size_t>(0));
	view.byteLength = ext.at("byteLength").get<size_t>();
	view.count = ext.at("count").get<size_t>();
	view.stride = ext.at("byteStride").get<size_t>();
	view.mode = ext.at("mode").get<std::string>();
	view.filter = ext.value<std::string>("filter", "NONE");

	if (view.bufferIndex >= doc.buffers.size()) {
		throw std::runtime_error("EXT_meshopt_compression: buffer index " + std::to_string(view.bufferIndex) + " out of range");
	}
	const bool attributes = view.mode == "ATTRIBUTES";
	if (!attributes && view.mode != "TRIANGLES" && view.mode != "INDICES") {
		throw std::runtime_error("EXT_meshopt_compression: unsupported mode '" + view.mode + "'");
	}
	const bool strideFits = attributes ? view.stride >= 4 && view.stride <= 256 && view.stride % 4 == 0 : view.stride == 2 || view.stride == 4;
	if (!strideFits || (view.mode == "TRIANGLES" && view.count % 3 != 0)) {
		throw std::runtime_error("EXT_meshopt_compression: stride " + std::to_string(view.stride) + " and count " + std::to_string(view.count) +
			" do not fit mode " + view.mode);
	}
	const bool filterFits = view.filter == "NONE" || (attributes && (view.filter == "EXPONENTIAL" ||
		(view.filter == "OCTAHEDRAL" && (view.stride == 4 || view.stride == 8)) || (view.filter == "QUATERNION" && view.stride == 8)));
	if (!filterFits) {
		throw std::runtime_error("EXT_meshopt_compression: filter '" + view.filter + "' does not fit mode " + view.mode + " and stride " +
			std::to_string(view.stride));
	}
	// The vertex codec spends at least two bits on each 256-byte run of one channel, and the index codecs a byte per triangle or
	// index, so nothing decodes to more than this.
	constexpr uint64_t kLargestExpansion = 1024;
	if (view.byteLength > doc.buffers[view.bufferIndex].StoredBytes() || view.count > view.byteLength * kLargestExpansion / view.stride) {
		throw std::runtime_error("EXT_meshopt_compression: " + std::to_string(view.count) + " elements cannot come from " +
			std::to_string(view.byteLength) + " bytes");
	}
	return view;
}

// An accessor whose elements all lie in the data it names, so its count may size an allocation.
AccessorInfo GetAccessorInfo(const ParsedDocument& doc, size_t accessorIndex) {
	const AccessorInfo info = GetAccessorInfo(doc.gltf, accessorIndex);
	const BufferViewInfo view = GetBufferViewInfo(doc.gltf, info.bufferViewIndex);
	const size_t elementBytes = NumComponentsForType(info.type) * BytesPerComponent(info.componentType);
	uint64_t length = 0;
	if (doc.hasMeshoptCompression && IsMeshoptCompressedView(doc.gltf, info.bufferViewIndex)) {
		const MeshoptView compressed = GetMeshoptView(doc, info.bufferViewIndex);
		length = static_cast<uint64_t>(compressed.count) * compressed.stride;
	}
	else {
		if (view.bufferIndex >= doc.buffers.size()) throw std::runtime_error("Buffer index out of range");
		length = GlTFAccessorRange::ViewBytes(view.byteOffset, view.byteLength, doc.buffers[view.bufferIndex].StoredBytes());
	}
	GlTFAccessorRange::RequireElements(info.count, elementBytes, view.byteStride == 0 ? elementBytes : view.byteStride, info.byteOffset, length);
	return info;
}

// EXT_meshopt_compression: decompress a bufferView and cache the result.
// Returns a pointer to the decompressed data vector (stable because it's in an unordered_map).
const ParsedDocument::DecodedView& GetDecompressedBufferView(ParsedDocument& doc, size_t bufferViewIndex) {
	// Fast path: check cache under lock.
	{
		std::lock_guard<std::mutex> lock(*doc.decompressedViewsMutex);
		auto it = doc.decompressedBufferViews.find(bufferViewIndex);
		if (it != doc.decompressedBufferViews.end()) {
			return it->second;
		}
	}

	const auto [compBufferIndex, compByteOffset, compByteLength, count, stride, mode, filter] = GetMeshoptView(doc, bufferViewIndex);

	// Read compressed data from the source buffer.
	std::unique_ptr<uint8_t[]> compressedData;
	size_t compressedSize = compByteLength;
	const BufferSource& compSource = doc.buffers[compBufferIndex];
	if (compSource.backing == BufferBacking::FileSpan) {
		if (compByteOffset > compSource.fileLength || compByteLength > compSource.fileLength - compByteOffset) {
			throw std::runtime_error("Buffer source range out of bounds: " + compSource.filePath.string());
		}
		ReadFileRangeInto(compSource.filePath, compSource.fileOffset + compByteOffset, compByteLength,
			[&](size_t bytes) { compressedData.reset(new uint8_t[(std::max)(bytes, size_t{ 1 })]); return compressedData.get(); });
	} else {
		auto bytes = ReadFromSource(compSource, compByteOffset, compByteLength);
		compressedData.reset(new uint8_t[(std::max)(bytes.size(), size_t{ 1 })]);
		std::memcpy(compressedData.get(), bytes.data(), bytes.size());
		compressedSize = bytes.size();
	}

	// Decompress into a buffer the decoder overwrites in full, so it is not zero-filled first.
	ParsedDocument::DecodedView decoded;
	decoded.size = count * stride;
	decoded.bytes.reset(new uint8_t[(std::max)(decoded.size, size_t{ 1 })]);
	uint8_t* const decompressed = decoded.bytes.get();
	int rc = -1;
	if (mode == "ATTRIBUTES") {
		rc = meshopt_decodeVertexBuffer(decompressed, count, stride,
			compressedData.get(), compressedSize);
	} else if (mode == "TRIANGLES") {
		rc = meshopt_decodeIndexBuffer(decompressed, count, stride,
			compressedData.get(), compressedSize);
	} else {
		rc = meshopt_decodeIndexSequence(decompressed, count, stride,
			compressedData.get(), compressedSize);
	}

	if (rc != 0) {
		throw std::runtime_error("EXT_meshopt_compression: meshopt decode failed for bufferView " +
			std::to_string(bufferViewIndex) + " (mode=" + mode + ")");
	}

	// Apply optional decode filter.
	if (filter == "OCTAHEDRAL") {
		meshopt_decodeFilterOct(decompressed, count, stride);
	} else if (filter == "QUATERNION") {
		meshopt_decodeFilterQuat(decompressed, count, stride);
	} else if (filter == "EXPONENTIAL") {
		meshopt_decodeFilterExp(decompressed, count, stride);
	}

	spdlog::debug("EXT_meshopt_compression: decompressed bufferView {} (mode={}, filter={}, count={}, stride={})",
		bufferViewIndex, mode, filter, count, stride);

	// Cache under lock.
	std::lock_guard<std::mutex> lock(*doc.decompressedViewsMutex);
	auto [it, inserted] = doc.decompressedBufferViews.emplace(bufferViewIndex, std::move(decoded));
	return it->second;
}

std::vector<uint8_t> ReadAccessorRawWindow(ParsedDocument& doc, size_t accessorIndex, size_t firstElement, size_t elementCount, size_t* outStride, size_t* outComponentCount, int* outComponentType) {
	const AccessorInfo accessor = GetAccessorInfo(doc, accessorIndex);
	const BufferViewInfo view = GetBufferViewInfo(doc.gltf, accessor.bufferViewIndex);

	const size_t componentCount = NumComponentsForType(accessor.type);
	const size_t componentBytes = BytesPerComponent(accessor.componentType);
	const size_t packedElementSize = componentCount * componentBytes;

	// For meshopt-compressed views, the stride comes from the extension, not the bufferView.
	const bool isMeshoptView = doc.hasMeshoptCompression &&
		IsMeshoptCompressedView(doc.gltf, accessor.bufferViewIndex);
	const size_t stride = view.byteStride == 0 ? packedElementSize : view.byteStride;

	if (elementCount == 0) {
		*outStride = stride;
		*outComponentCount = componentCount;
		*outComponentType = accessor.componentType;
		return {};
	}

	if (firstElement > accessor.count || elementCount > accessor.count - firstElement) {
		throw std::runtime_error("Accessor window out of bounds");
	}

	*outStride = stride;
	*outComponentCount = componentCount;
	*outComponentType = accessor.componentType;

	if (isMeshoptView) {
		// Read from the decompressed bufferView cache. The decompressed data
		// represents the full bufferView contents starting at byte 0, so we
		// offset from the accessor's byteOffset only (bufferView.byteOffset
		// was already accounted for during decompression).
		const auto& decompressed = GetDecompressedBufferView(doc, accessor.bufferViewIndex);
		const size_t relativeStart = accessor.byteOffset + firstElement * stride;
		const size_t bytesNeeded = (elementCount - 1) * stride + packedElementSize;

		if (relativeStart + bytesNeeded > decompressed.size) {
			throw std::runtime_error("Accessor range exceeds decompressed bufferView bounds");
		}

		return std::vector<uint8_t>(decompressed.bytes.get() + relativeStart,
			decompressed.bytes.get() + relativeStart + bytesNeeded);
	}

	if (view.bufferIndex >= doc.buffers.size()) {
		throw std::runtime_error("Buffer index out of range");
	}

	const uint64_t relativeStart = static_cast<uint64_t>(view.byteOffset + accessor.byteOffset + firstElement * stride);
	const uint64_t relativeEnd = relativeStart + static_cast<uint64_t>((elementCount - 1) * stride + packedElementSize);
	const uint64_t viewEnd = static_cast<uint64_t>(view.byteOffset + view.byteLength);

	if (relativeEnd > viewEnd) {
		throw std::runtime_error("Accessor range exceeds bufferView bounds");
	}

	return ReadFromSource(doc.buffers[view.bufferIndex], relativeStart, relativeEnd - relativeStart);
}

// Extension logging

void LogDeclaredExtensions(const json& gltf, const std::string& filePath) {
	auto readStringArray = [](const json& object, const char* key) {
		std::vector<std::string> values;
		if (!object.contains(key) || !object[key].is_array()) {
			return values;
		}

		const auto& array = object[key];
		values.reserve(array.size());
		for (const auto& entry : array) {
			if (entry.is_string()) {
				values.push_back(entry.get<std::string>());
			}
		}
		return values;
	};

	auto joinNames = [](const std::vector<std::string>& names) {
		std::string joined;
		for (size_t i = 0; i < names.size(); ++i) {
			if (i > 0) {
				joined += ", ";
			}
			joined += names[i];
		}
		return joined;
	};

	const auto extensionsUsed = readStringArray(gltf, "extensionsUsed");
	const auto extensionsRequired = readStringArray(gltf, "extensionsRequired");

	if (extensionsUsed.empty() && extensionsRequired.empty()) {
		spdlog::info("glTF extensions for {}: none declared", filePath);
		return;
	}

	if (!extensionsUsed.empty()) {
		spdlog::info("glTF extensionsUsed for {}: {}", filePath, joinNames(extensionsUsed));
	}
	else {
		spdlog::info("glTF extensionsUsed for {}: none", filePath);
	}

	if (!extensionsRequired.empty()) {
		spdlog::info("glTF extensionsRequired for {}: {}", filePath, joinNames(extensionsRequired));
	}
	else {
		spdlog::info("glTF extensionsRequired for {}: none", filePath);
	}
}

// Buffer content hashes

// Hashes a span of a file. 32 bytes at a time: a large scene's buffers are tens of gigabytes.
uint64_t HashFileSpan(const std::filesystem::path& path, uint64_t offset, uint64_t length) {
	constexpr uint64_t kBlockBytes = uint64_t{ 64 } << 20;
	std::array<uint64_t, 4> lanes{ 0x9E3779B185EBCA87ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x85EBCA77C2B2AE63ull };
	std::vector<uint8_t> block;
	for (uint64_t done = 0; done < length;) {
		const uint64_t bytes = (std::min)(kBlockBytes, length - done);
		block.assign(static_cast<size_t>((bytes + 31u) & ~uint64_t{ 31 }), 0u); // the last stripe is padded with zeros
		ReadFileRangeInto(path, offset + done, bytes, [&](size_t) { return block.data(); });
		for (size_t at = 0; at < block.size(); at += 32u) {
			std::array<uint64_t, 4> words;
			std::memcpy(words.data(), block.data() + at, sizeof(words));
			for (size_t lane = 0; lane < lanes.size(); ++lane) {
				lanes[lane] = (lanes[lane] ^ words[lane]) * 0x9E3779B97F4A7C15ull;
				lanes[lane] ^= lanes[lane] >> 32;
			}
		}
		done += bytes;
	}
	return HashBytes(HashBytes(kFnvOffsetBasis, lanes.data(), sizeof(lanes)), &length, sizeof(length));
}

// Content hashes of the buffers this cache root has seen, by path and span, each valid while its file keeps its size and write time.
// So only a new or changed buffer is read: a later load asks for the file's size and time and nothing else.
class BufferContentHashes {
public:
	static BufferContentHashes& Get() {
		static BufferContentHashes hashes;
		return hashes;
	}

	uint64_t HashOf(const std::filesystem::path& path, uint64_t offset, uint64_t length) {
		const auto key = Key(path, offset, length);
		const auto stamp = Measure(path);
		{
			std::lock_guard lock(m_mutex);
			if (const auto known = m_entries.find(key); stamp && known != m_entries.end() && known->second.stamp == *stamp) {
				return known->second.hash;
			}
		}
		const auto begin = std::chrono::steady_clock::now();
		const uint64_t hash = HashFileSpan(path, offset, length);
		spdlog::info("glTF: hashed {} MiB of {} in {} ms (once per version of the file)", length >> 20, path.string(),
			std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count());
		// A file written to meanwhile is hashed again next time.
		if (stamp && Measure(path) == stamp) {
			std::lock_guard lock(m_mutex);
			m_entries.insert_or_assign(key, Entry{ *stamp, hash });
			Append(key, Entry{ *stamp, hash });
		}
		return hash;
	}

private:
	struct Stamp {
		uint64_t size = 0;
		int64_t writeTime = 0;
		bool operator==(const Stamp&) const = default;
	};
	struct Entry {
		Stamp stamp;
		uint64_t hash = 0;
	};

	BufferContentHashes() : m_file(GetCacheFilePath(L"buffer_hashes.tsv", L"gltf")) {
		std::ifstream in(m_file, std::ios::binary);
		// "<hash> <size> <write time>\t<offset> <length> <path>": the last line of a key holds.
		for (std::string line; std::getline(in, line);) {
			const auto tab = line.find('\t');
			if (tab == std::string::npos) continue;
			Entry entry;
			std::istringstream values(line.substr(0, tab));
			if (!(values >> std::hex >> entry.hash >> std::dec >> entry.stamp.size >> entry.stamp.writeTime)) continue;
			m_entries.insert_or_assign(line.substr(tab + 1), entry);
		}
	}

	static std::string Key(const std::filesystem::path& path, uint64_t offset, uint64_t length) {
		std::error_code ec;
		const auto absolute = std::filesystem::absolute(path, ec);
		const auto text = (ec ? path : absolute).lexically_normal().u8string();
		return std::to_string(offset) + " " + std::to_string(length) + " " + std::string(text.begin(), text.end());
	}

	static std::optional<Stamp> Measure(const std::filesystem::path& path) {
		std::error_code ec;
		const std::filesystem::directory_entry entry(path, ec);
		const auto size = entry.file_size(ec);
		if (ec) return std::nullopt;
		const auto time = entry.last_write_time(ec);
		if (ec) return std::nullopt;
		return Stamp{ static_cast<uint64_t>(size), static_cast<int64_t>(time.time_since_epoch().count()) };
	}

	void Append(const std::string& key, const Entry& entry) {
		char values[80];
		std::snprintf(values, sizeof(values), "%016llx %llu %lld\t", static_cast<unsigned long long>(entry.hash),
			static_cast<unsigned long long>(entry.stamp.size), static_cast<long long>(entry.stamp.writeTime));
		std::ofstream out(m_file, std::ios::binary | std::ios::app);
		out << values + key + "\n" << std::flush;
		if (!out) spdlog::warn("glTF: could not write '{}': the next run hashes this buffer again", m_file.string());
	}

	std::filesystem::path m_file;
	std::mutex m_mutex;
	std::unordered_map<std::string, Entry> m_entries;
};

// Document parsing

ParsedDocument ParseDocument(const std::string& filePath) {
	const std::filesystem::path path(filePath);
	if (!std::filesystem::is_regular_file(path)) {
		throw std::runtime_error("glTF file not found: " + filePath);
	}

	ParsedDocument doc;
	std::string extension = path.extension().string();
	std::transform(extension.begin(), extension.end(), extension.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	std::optional<GLBChunkSpan> glbJsonChunk;
	std::optional<GLBChunkSpan> glbBinChunk;
	uint64_t contentHash = kFnvOffsetBasis;

	if (extension == ".glb") {
		const uint64_t fileSize = GetFileSize(path);
		const GLBHeader header = ReadGLBHeader(path);
		if (header.length != fileSize) {
			spdlog::warn("GLB length header ({}) differs from file size ({}) for {}",
				header.length, fileSize, filePath);
		}

		const auto chunks = ReadGLBChunkSpans(path, fileSize);
		for (const auto& chunk : chunks) {
			if (chunk.type == kJsonChunkType && !glbJsonChunk.has_value()) {
				glbJsonChunk = chunk;
			}
			else if (chunk.type == kBinChunkType && !glbBinChunk.has_value()) {
				glbBinChunk = chunk;
			}
		}

		if (!glbJsonChunk.has_value()) {
			throw std::runtime_error("GLB JSON chunk not found");
		}

		auto jsonBytes = ReadFileRange(path, glbJsonChunk->dataOffset, glbJsonChunk->length);
		contentHash = HashBytes(contentHash, jsonBytes.data(), jsonBytes.size());
		doc.gltf = json::parse(jsonBytes.begin(), jsonBytes.end());
	}
	else {
		std::ifstream stream(path, std::ios::binary);
		if (!stream) {
			throw std::runtime_error("Failed to open glTF JSON: " + filePath);
		}
		const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		contentHash = HashBytes(contentHash, text.data(), text.size());
		doc.gltf = json::parse(text);
	}

	if (!doc.gltf.contains("buffers") || doc.gltf["buffers"].empty()) {
		throw std::runtime_error("glTF contains no buffers");
	}

	// Detect EXT_meshopt_compression usage.
	if (doc.gltf.contains("extensionsUsed") && doc.gltf["extensionsUsed"].is_array()) {
		for (const auto& ext : doc.gltf["extensionsUsed"]) {
			if (ext.is_string() && ext.get<std::string>() == "EXT_meshopt_compression") {
				doc.hasMeshoptCompression = true;
				spdlog::info("glTF: EXT_meshopt_compression detected in {}", filePath);
				break;
			}
		}
	}

	const std::filesystem::path parent = path.parent_path();

	for (size_t bufferIndex = 0; bufferIndex < doc.gltf["buffers"].size(); ++bufferIndex) {
		const auto& buffer = doc.gltf["buffers"][bufferIndex];
		BufferSource source;

		if (buffer.contains("uri")) {
			const std::string uri = buffer["uri"].get<std::string>();
			if (GlTFUri::IsData(uri)) {
				source.backing = BufferBacking::DataUri;
				source.dataUri = uri;
				source.fileLength = buffer.value<uint64_t>("byteLength", static_cast<uint64_t>(0));
			}
			else {
				source.backing = BufferBacking::FileSpan;
				source.filePath = parent / GlTFUri::ToRelativePath(uri);
				source.fileOffset = 0;
				const uint64_t actualLength = GetFileSize(source.filePath);
				const uint64_t declaredLength = buffer.value<uint64_t>("byteLength", actualLength);
				if (declaredLength != actualLength) {
					spdlog::warn(
						"glTF buffer byteLength mismatch for {} (declared={}, actual={}); using actual size",
						source.filePath.string(), declaredLength, actualLength);
				}
				source.fileLength = actualLength;
			}
		}
		else {
			// The extension marks its placeholders, which a .glb has besides the buffer that is its binary chunk.
			const bool markedFallback = buffer.value(json::json_pointer("/extensions/EXT_meshopt_compression/fallback"), false);
			if (extension != ".glb" || markedFallback) {
				if (doc.hasMeshoptCompression) {
					// EXT_meshopt_compression: URI-less buffers are fallback placeholders.
					// The actual data is stored on bufferViews via the extension and will
					// be decompressed on demand, but we still need this buffer entry for
					// the extension's compressed data references.
					source.backing = BufferBacking::Fallback;
					source.fileLength = buffer.value<uint64_t>("byteLength", static_cast<uint64_t>(0));
					spdlog::debug("glTF: buffer[{}] is a meshopt fallback (no URI, byteLength={})",
						bufferIndex, source.fileLength);
					doc.buffers.push_back(std::move(source));
					continue;
				}
				// Dump buffer object and top-level extensions for diagnostics.
				std::string bufferDump = buffer.dump(2);
				std::string extensionsUsed;
				if (doc.gltf.contains("extensionsUsed")) {
					extensionsUsed = doc.gltf["extensionsUsed"].dump();
				}
				std::string extensionsRequired;
				if (doc.gltf.contains("extensionsRequired")) {
					extensionsRequired = doc.gltf["extensionsRequired"].dump();
				}
				std::string bufferExtensions;
				if (buffer.contains("extensions")) {
					bufferExtensions = buffer["extensions"].dump(2);
				}
				spdlog::error("Buffer [{}] has no 'uri' field in non-GLB file: {}", bufferIndex, filePath);
				spdlog::error("  Buffer object: {}", bufferDump);
				if (!bufferExtensions.empty())
					spdlog::error("  Buffer extensions: {}", bufferExtensions);
				if (!extensionsUsed.empty())
					spdlog::error("  extensionsUsed: {}", extensionsUsed);
				if (!extensionsRequired.empty())
					spdlog::error("  extensionsRequired: {}", extensionsRequired);
				spdlog::error("  Total buffers in file: {}", doc.gltf["buffers"].size());
				throw std::runtime_error(
					"Non-GLB buffer[" + std::to_string(bufferIndex) + "] missing URI in " + filePath
					+ (extensionsRequired.empty() ? "" : " (extensionsRequired: " + extensionsRequired + ")"));
			}
			if (!glbBinChunk.has_value()) {
				throw std::runtime_error("GLB binary chunk not found");
			}

			source.backing = BufferBacking::FileSpan;
			source.filePath = path;
			source.fileOffset = glbBinChunk->dataOffset;
			const uint64_t actualLength = static_cast<uint64_t>(glbBinChunk->length);
			const uint64_t declaredLength = buffer.value<uint64_t>("byteLength", actualLength);
			if (declaredLength != actualLength) {
				spdlog::warn(
					"GLB buffer byteLength mismatch in {} (declared={}, binChunk={}); using bin chunk size",
					filePath, declaredLength, actualLength);
			}
			source.fileLength = actualLength;
		}

		doc.buffers.push_back(std::move(source));
	}

	// The content of the buffers outside the JSON too: an export can move vertices without changing a byte of the JSON or a size.
	for (const auto& buffer : doc.buffers) {
		contentHash = HashBytes(contentHash, &buffer.fileLength, sizeof(buffer.fileLength));
		if (buffer.backing == BufferBacking::FileSpan) {
			const uint64_t bufferHash = BufferContentHashes::Get().HashOf(buffer.filePath, buffer.fileOffset, buffer.fileLength);
			contentHash = HashBytes(contentHash, &bufferHash, sizeof(bufferHash));
		}
	}
	char hashText[17];
	std::snprintf(hashText, sizeof(hashText), "%016llx", static_cast<unsigned long long>(contentHash));
	doc.sourceIdentifier = "gltf://" + path.filename().string() + "#" + hashText;
	doc.sourcePath = path;

	return doc;
}

// Index reading

std::vector<uint32_t> ReadAllIndices(ParsedDocument& doc, const json& primitive, size_t vertexCount) {
	std::vector<uint32_t> indices;
	if (primitive.contains("indices")) {
		const size_t accessorIndex = primitive["indices"].get<size_t>();
		const AccessorInfo indexAccessor = GetAccessorInfo(doc, accessorIndex);
		if (NumComponentsForType(indexAccessor.type) != 1) {
			throw std::runtime_error("Index accessor must be SCALAR");
		}
		if (indexAccessor.componentType != 5121 && indexAccessor.componentType != 5123 && indexAccessor.componentType != 5125) {
			throw std::runtime_error("Index accessor must hold unsigned integers");
		}

		indices.reserve(indexAccessor.count);
		constexpr size_t kIndexChunkSize = 131072;
		for (size_t firstIndex = 0; firstIndex < indexAccessor.count; firstIndex += kIndexChunkSize) {
			const size_t chunkIndexCount = std::min(kIndexChunkSize, indexAccessor.count - firstIndex);
			size_t indexStride = 0;
			size_t indexComponents = 0;
			int indexComponentType = 0;
			const auto indexBytes = ReadAccessorRawWindow(doc, accessorIndex, firstIndex, chunkIndexCount, &indexStride, &indexComponents, &indexComponentType);
			if (indexComponents != 1) {
				throw std::runtime_error("Index accessor component mismatch");
			}

			for (size_t i = 0; i < chunkIndexCount; ++i) {
				const size_t indexBase = i * indexStride;
				indices.push_back(static_cast<uint32_t>(ReadComponentAsDouble(indexBytes, indexComponentType, indexBase)));
			}
		}
	}
	else {
		indices.reserve(vertexCount);
		for (size_t i = 0; i < vertexCount; ++i) {
			indices.push_back(static_cast<uint32_t>(i));
		}
	}
	// The builders below take whole triangles of existing vertices for granted.
	indices.resize(indices.size() - indices.size() % 3);
	if (indices.empty()) throw std::runtime_error("Primitive has no whole triangle");
	if (*std::max_element(indices.begin(), indices.end()) >= vertexCount) throw std::runtime_error("Primitive index names a vertex past its last");
	return indices;
}

// The set a TEXCOORD_n attribute names. Every set up to the highest one is stored, so a damaged number must not size them.
uint32_t TexcoordSetIndex(const std::string& attributeName) {
	const unsigned long set = std::stoul(attributeName.substr(strlen("TEXCOORD_")));
	if (set > 255u) throw std::runtime_error("glTF attribute " + attributeName + " names too high a UV set");
	return static_cast<uint32_t>(set);
}

// Normal generation

std::vector<XMFLOAT3> ComputeSmoothNormals(
	ParsedDocument& doc,
	size_t positionAccessorIndex,
	size_t vertexCount,
	const std::vector<uint32_t>& indices)
{
	// Read all positions
	const AccessorInfo positionAccessor = GetAccessorInfo(doc, positionAccessorIndex);
	std::vector<XMFLOAT3> positions(vertexCount);
	constexpr size_t kChunkSize = 32768;
	for (size_t first = 0; first < vertexCount; first += kChunkSize) {
		const size_t count = std::min(kChunkSize, vertexCount - first);
		size_t stride = 0, components = 0;
		int componentType = 0;
		const auto bytes = ReadAccessorRawWindow(doc, positionAccessorIndex, first, count, &stride, &components, &componentType);
		const size_t componentBytes = BytesPerComponent(componentType);
		for (size_t i = 0; i < count; ++i) {
			const size_t base = i * stride;
			positions[first + i] = XMFLOAT3(
				static_cast<float>(ReadComponentAsDouble(bytes, componentType, base + componentBytes * 0, positionAccessor.normalized)),
				static_cast<float>(ReadComponentAsDouble(bytes, componentType, base + componentBytes * 1, positionAccessor.normalized)),
				static_cast<float>(ReadComponentAsDouble(bytes, componentType, base + componentBytes * 2, positionAccessor.normalized)));
		}
	}

	// Accumulate area-weighted face normals per vertex
	std::vector<XMFLOAT3> normals(vertexCount, XMFLOAT3(0.0f, 0.0f, 0.0f));
	for (size_t tri = 0; tri + 2 < indices.size(); tri += 3) {
		const uint32_t i0 = indices[tri + 0];
		const uint32_t i1 = indices[tri + 1];
		const uint32_t i2 = indices[tri + 2];
		if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) {
			continue;
		}

		const XMFLOAT3& p0 = positions[i0];
		const XMFLOAT3& p1 = positions[i1];
		const XMFLOAT3& p2 = positions[i2];
		const float e1x = p1.x - p0.x, e1y = p1.y - p0.y, e1z = p1.z - p0.z;
		const float e2x = p2.x - p0.x, e2y = p2.y - p0.y, e2z = p2.z - p0.z;

		const XMFLOAT3 faceNormal(
			e1y * e2z - e1z * e2y,
			e1z * e2x - e1x * e2z,
			e1x * e2y - e1y * e2x);

		const float lenSq = faceNormal.x * faceNormal.x + faceNormal.y * faceNormal.y + faceNormal.z * faceNormal.z;
		if (lenSq <= 1e-20f) {
			continue;
		}

		normals[i0].x += faceNormal.x; normals[i0].y += faceNormal.y; normals[i0].z += faceNormal.z;
		normals[i1].x += faceNormal.x; normals[i1].y += faceNormal.y; normals[i1].z += faceNormal.z;
		normals[i2].x += faceNormal.x; normals[i2].y += faceNormal.y; normals[i2].z += faceNormal.z;
	}

	// Normalize
	for (size_t i = 0; i < vertexCount; ++i) {
		const float lenSq = normals[i].x * normals[i].x + normals[i].y * normals[i].y + normals[i].z * normals[i].z;
		if (lenSq > 1e-20f) {
			const float invLen = 1.0f / std::sqrt(lenSq);
			normals[i].x *= invLen;
			normals[i].y *= invLen;
			normals[i].z *= invLen;
		}
	}

	return normals;
}

// Per-primitive Preprocessing

// nullopt: cacheOnly and the primitive is not cached.
// Stage 6 material appearance (docs/clod-appearance-stage6.md): a primitive's base colour for the CLod builder's colour-weighted
// texture term, read only when that term is enabled. Images are read from the file as encoded, hashed by content once per
// process, and decoded on demand by the builder; a decoded image is shared by the builds holding it and freed after them.

// The encoded bytes of a glTF image: a data or file URI, or a bufferView of a file-backed buffer (the GLB binary chunk for a
// URI-less buffer of a .glb). Empty when it cannot be read.
std::vector<uint8_t> ReadImageBytes(const json& gltf, const std::filesystem::path& sourcePath, size_t imageIndex) {
	try {
		if (!gltf.contains("images") || imageIndex >= gltf["images"].size()) return {};
		const json& image = gltf["images"][imageIndex];
		if (image.contains("uri")) {
			const std::string uri = image["uri"].get<std::string>();
			if (GlTFUri::IsData(uri)) return DecodeDataUri(uri);
			const std::filesystem::path file = sourcePath.parent_path() / GlTFUri::ToRelativePath(uri);
			return ReadFileRange(file, 0, GetFileSize(file));
		}
		if (!image.contains("bufferView") || !gltf.contains("bufferViews")) return {};
		const size_t viewIndex = image["bufferView"].get<size_t>();
		if (viewIndex >= gltf["bufferViews"].size()) return {};
		const BufferViewInfo view = GetBufferViewInfo(gltf, viewIndex);
		if (!gltf.contains("buffers") || view.bufferIndex >= gltf["buffers"].size()) return {};
		const json& buffer = gltf["buffers"][view.bufferIndex];
		if (buffer.contains("uri")) {
			const std::string uri = buffer["uri"].get<std::string>();
			if (GlTFUri::IsData(uri)) {
				const std::vector<uint8_t> bytes = DecodeDataUri(uri);
				if (GlTFAccessorRange::ViewBytes(view.byteOffset, view.byteLength, bytes.size()) != view.byteLength) return {};
				return std::vector<uint8_t>(bytes.begin() + view.byteOffset, bytes.begin() + view.byteOffset + view.byteLength);
			}
			return ReadFileRange(sourcePath.parent_path() / GlTFUri::ToRelativePath(uri), view.byteOffset, view.byteLength);
		}
		const uint64_t fileSize = GetFileSize(sourcePath);
		for (const GLBChunkSpan& chunk : ReadGLBChunkSpans(sourcePath, fileSize)) {
			if (chunk.type != kBinChunkType) continue;
			if (GlTFAccessorRange::ViewBytes(view.byteOffset, view.byteLength, chunk.length) != view.byteLength) return {};
			return ReadFileRange(sourcePath, chunk.dataOffset + view.byteOffset, view.byteLength);
		}
	}
	catch (const std::bad_alloc&) {
		// Not the image's fault: an unreadable image hashes as 0, which would key the primitive's cache differently from a run
		// that read it. The primitive fails (and is retried) instead.
		throw;
	}
	catch (const std::exception& error) {
		spdlog::warn("glTF {}: image {} cannot be read for the CLod texture term: {}", sourcePath.string(), imageIndex, error.what());
	}
	return {};
}

// One image of one source file, process-wide: its content hash (computed once) and its decoded mip chain while any build holds it
// (or the recent decodes below keep it). An image that does not decode is not read again.
struct AppearanceImage {
	std::once_flag hashOnce;
	uint64_t contentHash = 0; // 0: unreadable
	std::mutex decodeMutex;
	std::weak_ptr<const org::clod::clod_texture::Texture> decoded;
	bool undecodable = false;
};

// The most recent decodes, kept alive up to a byte budget, so builds of meshes sharing an image one after another decode it once.
void KeepRecentDecode(std::shared_ptr<const org::clod::clod_texture::Texture> texture) {
	constexpr size_t kBudgetBytes = size_t{ 1 } << 30;
	static std::mutex mutex;
	static std::deque<std::pair<std::shared_ptr<const org::clod::clod_texture::Texture>, size_t>> recent;
	static size_t heldBytes = 0;
	size_t bytes = 0;
	for (const std::vector<uint8_t>& mip : texture->mips) bytes += mip.size();
	std::lock_guard lock(mutex);
	recent.emplace_back(std::move(texture), bytes);
	heldBytes += bytes;
	while (heldBytes > kBudgetBytes && recent.size() > 1u) {
		heldBytes -= recent.front().second;
		recent.pop_front();
	}
}

AppearanceImage& GetAppearanceImage(const std::filesystem::path& sourcePath, size_t imageIndex) {
	static std::mutex mutex;
	static std::unordered_map<std::string, std::unique_ptr<AppearanceImage>> images;
	const std::string key = sourcePath.lexically_normal().string() + "#" + std::to_string(imageIndex);
	std::lock_guard lock(mutex);
	auto& entry = images[key];
	if (!entry) entry = std::make_unique<AppearanceImage>();
	return *entry;
}

uint64_t AppearanceImageHash(const json& gltf, const std::filesystem::path& sourcePath, size_t imageIndex) {
	AppearanceImage& image = GetAppearanceImage(sourcePath, imageIndex);
	std::call_once(image.hashOnce, [&] {
		const std::vector<uint8_t> bytes = ReadImageBytes(gltf, sourcePath, imageIndex);
		image.contentHash = bytes.empty() ? 0u : org::clod::clod_texture::HashBytes(bytes.data(), bytes.size());
		// A KTX2 the decoder reads also carries the decoder's revision: builds from before it did (or from another revision)
		// weighed it as undecodable, and must not be reused. Other images keep their hash as it was.
		if (const uint32_t decoder = org::clod::clod_texture::Ktx2DecoderIdentity(bytes); decoder != 0u && image.contentHash != 0u) {
			image.contentHash = org::clod::clod_texture::HashBytes(&decoder, sizeof(decoder), image.contentHash);
		}
	});
	return image.contentHash;
}

// Decodes image `documentImage` of `document` (the source's JSON, or an excerpt of it), sharing the result under the image's
// place in the source (sourceImage).
std::shared_ptr<const org::clod::clod_texture::Texture> DecodeAppearanceImage(
	const json& document, size_t documentImage, const std::filesystem::path& sourcePath, size_t sourceImage) {
	AppearanceImage& image = GetAppearanceImage(sourcePath, sourceImage);
	std::lock_guard lock(image.decodeMutex);
	if (auto held = image.decoded.lock()) return held;
	if (image.undecodable) return nullptr;
	const std::vector<uint8_t> bytes = ReadImageBytes(document, sourcePath, documentImage);
	if (bytes.empty() || bytes.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
		image.undecodable = true;
		return nullptr;
	}
	if (org::clod::clod_texture::IsKtx2(bytes)) {
		std::string error;
		std::shared_ptr<const org::clod::clod_texture::Texture> result = org::clod::clod_texture::DecodeKtx2(bytes, &error);
		if (result == nullptr) {
			image.undecodable = true;
			spdlog::warn("glTF {}: image {} (KTX2: {}) does not decode for the CLod texture term; its meshes keep the binary term", sourcePath.string(),
				sourceImage, error);
			return nullptr;
		}
		image.decoded = result;
		KeepRecentDecode(result);
		return result;
	}
	int w = 0, h = 0, channels = 0;
	stbi_uc* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
	if (pixels == nullptr && stbi_failure_reason() != nullptr && std::strcmp(stbi_failure_reason(), "outofmem") == 0) {
		// Out of memory is not undecodable: remembering it would build this image's meshes with the binary term from now on.
		throw std::bad_alloc();
	}
	if (pixels == nullptr || w <= 0 || h <= 0) {
		stbi_image_free(pixels);
		image.undecodable = true;
		spdlog::warn("glTF {}: image {} does not decode for the CLod texture term; its meshes keep the binary term", sourcePath.string(), sourceImage);
		return nullptr;
	}
	auto texture = std::make_shared<org::clod::clod_texture::Texture>();
	texture->width = static_cast<uint32_t>(w);
	texture->height = static_cast<uint32_t>(h);
	texture->mips.emplace_back(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
	stbi_image_free(pixels);
	org::clod::clod_texture::BuildMips(*texture);
	std::shared_ptr<const org::clod::clod_texture::Texture> result = std::move(texture);
	image.decoded = result;
	KeepRecentDecode(result);
	return result;
}

// The appearance of a primitive's material (glTF's default material without one), with its content hash. The decode callback
// keeps only an excerpt of the document: the image, its bufferView and buffer.
std::shared_ptr<org::clod::ClusterLODMaterialAppearance> DescribePrimitiveAppearance(
	const json& gltf, const std::filesystem::path& sourcePath, size_t meshIndex, size_t primitiveIndex) {
	const json& primitive = gltf.at("meshes").at(meshIndex).at("primitives").at(primitiveIndex);
	auto appearance = std::make_shared<org::clod::ClusterLODMaterialAppearance>();
	appearance->hasVertexColors = primitive.contains("attributes") && primitive["attributes"].contains("COLOR_0");
	int64_t imageIndex = -1;
	if (primitive.contains("material") && gltf.contains("materials") && primitive["material"].get<size_t>() < gltf["materials"].size()) {
		const json& material = gltf["materials"][primitive["material"].get<size_t>()];
		if (const auto pbr = material.find("pbrMetallicRoughness"); pbr != material.end()) {
			if (const auto factor = pbr->find("baseColorFactor"); factor != pbr->end() && factor->is_array() && factor->size() == 4u) {
				for (size_t c = 0; c < 4u; ++c) appearance->baseColorFactor[c] = (*factor)[c].get<float>();
			}
			if (const auto texture = pbr->find("baseColorTexture"); texture != pbr->end()) {
				const size_t textureIndex = texture->value("index", size_t{ 0 });
				appearance->baseColorTexCoord = texture->value("texCoord", 0u);
				if (gltf.contains("textures") && textureIndex < gltf["textures"].size()) {
					// KHR_texture_basisu's KTX2 image when there is one (as the loader draws it), else the image.
					const json& textureJson = gltf["textures"][textureIndex];
					const json* sourceJson = textureJson.contains("source") ? &textureJson["source"] : nullptr;
					if (textureJson.contains("extensions") && textureJson["extensions"].contains("KHR_texture_basisu")) {
						const json& basisu = textureJson["extensions"]["KHR_texture_basisu"];
						if (basisu.contains("source")) sourceJson = &basisu["source"];
					}
					const int64_t source = sourceJson != nullptr ? sourceJson->get<int64_t>() : -1;
					if (source >= 0 && gltf.contains("images") && static_cast<size_t>(source) < gltf["images"].size()) imageIndex = source;
				}
				// KHR_texture_transform: offset, rotation and scale as one affine UV matrix (T * R * S), and its texCoord override.
				if (texture->contains("extensions") && (*texture)["extensions"].contains("KHR_texture_transform")) {
					const json& transform = (*texture)["extensions"]["KHR_texture_transform"];
					std::array<float, 2> offset{ 0.0f, 0.0f }, scale{ 1.0f, 1.0f };
					if (transform.contains("offset") && transform["offset"].size() == 2u) offset = { transform["offset"][0].get<float>(), transform["offset"][1].get<float>() };
					if (transform.contains("scale") && transform["scale"].size() == 2u) scale = { transform["scale"][0].get<float>(), transform["scale"][1].get<float>() };
					const float rotation = transform.value("rotation", 0.0f);
					const float c = std::cos(rotation), s = std::sin(rotation);
					appearance->hasBaseColorUvTransform = true;
					appearance->baseColorUvTransform = { c * scale[0], s * scale[1], offset[0], -s * scale[0], c * scale[1], offset[1] };
					appearance->baseColorTexCoord = transform.value("texCoord", appearance->baseColorTexCoord);
				}
			}
		}
		appearance->alphaMasked = material.value("alphaMode", std::string("OPAQUE")) == "MASK";
		appearance->alphaCutoff = material.value("alphaCutoff", 0.5f);
	}
	appearance->hasBaseColorTexture = imageIndex >= 0;
	uint64_t hash = org::clod::clod_texture::HashBytes(appearance->baseColorFactor.data(), sizeof(float) * 4u);
	const uint32_t flags = (appearance->hasBaseColorTexture ? 1u : 0u) | (appearance->hasVertexColors ? 2u : 0u) | (appearance->alphaMasked ? 4u : 0u);
	hash = org::clod::clod_texture::HashBytes(&flags, sizeof(flags), hash);
	hash = org::clod::clod_texture::HashBytes(&appearance->baseColorTexCoord, sizeof(uint32_t), hash);
	hash = org::clod::clod_texture::HashBytes(&appearance->alphaCutoff, sizeof(float), hash);
	if (appearance->hasBaseColorUvTransform) {
		// Only with a transform, so the hashes of untransformed materials stay as they were.
		hash = org::clod::clod_texture::HashBytes(appearance->baseColorUvTransform.data(), sizeof(float) * 6u, hash);
	}
	if (appearance->hasBaseColorTexture) {
		const size_t sourceImage = static_cast<size_t>(imageIndex);
		const uint64_t imageHash = AppearanceImageHash(gltf, sourcePath, sourceImage);
		hash = org::clod::clod_texture::HashBytes(&imageHash, sizeof(imageHash), hash);
		json excerpt = json::object();
		json imageJson = gltf["images"][sourceImage];
		if (imageJson.contains("bufferView") && gltf.contains("bufferViews") && imageJson["bufferView"].get<size_t>() < gltf["bufferViews"].size()) {
			json view = gltf["bufferViews"][imageJson["bufferView"].get<size_t>()];
			const size_t bufferIndex = view.value("buffer", size_t{ 0 });
			if (gltf.contains("buffers") && bufferIndex < gltf["buffers"].size()) excerpt["buffers"] = json::array({ gltf["buffers"][bufferIndex] });
			view["buffer"] = 0;
			excerpt["bufferViews"] = json::array({ std::move(view) });
			imageJson["bufferView"] = 0;
		}
		excerpt["images"] = json::array({ std::move(imageJson) });
		appearance->decodeBaseColor = [excerpt = std::move(excerpt), sourcePath, sourceImage] {
			return DecodeAppearanceImage(excerpt, 0u, sourcePath, sourceImage);
		};
	}
	appearance->contentHash = hash != 0u ? hash : 1u;
	return appearance;
}

// Whether builds of this source weigh texture damage by colour or write UV remaps (the effective settings, environment included),
// so need the material's appearance. Once per source:
// the settings lookup logs when an asset override matches.
bool TextureColorActiveFor(const std::string& sourceIdentifier) {
	static std::mutex mutex;
	static std::unordered_map<std::string, bool> active;
	std::lock_guard lock(mutex);
	if (const auto it = active.find(sourceIdentifier); it != active.end()) return it->second;
	return active[sourceIdentifier] = org::clod::ClusterLODMaterialAppearanceWanted(org::clod::GetDefaultBuilderSettings(sourceIdentifier));
}

// What the primitive's material lets through, for an entry that can have voxels. Null for a material that is not alpha masked, or
// whose image has no texel to discard.
std::shared_ptr<const org::clod::VoxelCoverageMaterial> DescribePrimitiveCoverage(
	const json& gltf, const std::string& sourceIdentifier, const std::filesystem::path& sourcePath, size_t meshIndex, size_t primitiveIndex, bool doubleSided) {
	const json& primitive = gltf.at("meshes").at(meshIndex).at("primitives").at(primitiveIndex);
	if (!primitive.contains("material") || !gltf.contains("materials") || primitive["material"].get<size_t>() >= gltf["materials"].size()) return nullptr;
	const json& material = gltf["materials"][primitive["material"].get<size_t>()];
	if (material.value("alphaMode", std::string("OPAQUE")) != "MASK") return nullptr;
	if (!br::import::MayMakeVoxels(org::clod::GetDefaultBuilderSettings(sourceIdentifier), doubleSided)) return nullptr;
	const auto appearance = DescribePrimitiveAppearance(gltf, sourcePath, meshIndex, primitiveIndex);
	const std::uint8_t reference = AlphaCoverageReference(true, appearance->alphaCutoff, appearance->baseColorFactor[3]);
	if (reference == 0u || !appearance->hasBaseColorTexture) return nullptr;
	br::import::AlphaCoverage coverage;
	coverage.mask = br::import::LoadAlphaCoverageMask(std::format("gltf:{}#{:016x}", sourcePath.generic_string(), appearance->contentHash), reference, [&] {
		br::import::AlphaCoverageImage image;
		if (const auto decoded = appearance->decodeBaseColor(); decoded && !decoded->mips.empty()) {
			image = { decoded->width, decoded->height, decoded->mips.front() };
		}
		return image;
	});
	const auto& m = appearance->baseColorUvTransform;
	coverage.uvScale = { m[0], m[4] };
	coverage.uvSkew = { m[1], m[3] };
	coverage.uvOffset = { m[2], m[5] };
	coverage.uvSet = appearance->baseColorTexCoord;
	coverage.voxelsKeepUvSet = coverage.uvSet != 0u; // it is the base colour's
	const json& texture = gltf["textures"][material["pbrMetallicRoughness"]["baseColorTexture"].value("index", size_t{ 0 })];
	if (texture.contains("sampler") && gltf.contains("samplers") && texture["sampler"].get<size_t>() < gltf["samplers"].size()) {
		const json& sampler = gltf["samplers"][texture["sampler"].get<size_t>()];
		for (const auto& [name, axis] : { std::pair{ "wrapS", std::uint8_t{ 2 } }, std::pair{ "wrapT", std::uint8_t{ 1 } } }) {
			constexpr int kClampToEdge = 33071, kMirroredRepeat = 33648;
			const int mode = sampler.value(name, 10497);
			if (mode == kClampToEdge) coverage.textureClampMode &= static_cast<std::uint8_t>(~axis);
			if (mode == kMirroredRepeat) coverage.mirror |= axis;
		}
	}
	return coverage.Material();
}

std::optional<MeshPreprocessResult> BuildPrimitivePreprocessData(
	ParsedDocument& doc,
	const json& primitive,
	size_t meshIndex,
	size_t primitiveIndex,
	bool cacheOnly,
	bool* outCacheHit)
{
	const int primitiveMode = primitive.value("mode", kTrianglesMode);
	if (primitiveMode != kTrianglesMode) {
		throw std::runtime_error("Only TRIANGLES primitive mode is supported in v1");
	}

	if (!primitive.contains("attributes") || !primitive["attributes"].contains("POSITION")) {
		throw std::runtime_error("Primitive missing POSITION accessor");
	}

	const auto& attributes = primitive["attributes"];

	const size_t positionAccessorIndex = attributes["POSITION"].get<size_t>();
	const AccessorInfo positionAccessor = GetAccessorInfo(doc, positionAccessorIndex);
	if (NumComponentsForType(positionAccessor.type) != 3) {
		throw std::runtime_error("POSITION accessor must be VEC3");
	}

	const size_t vertexCount = positionAccessor.count;

	bool hasNormals = false;
	size_t normalAccessorIndex = 0;
	AccessorInfo normalAccessor;
	if (attributes.contains("NORMAL")) {
		normalAccessorIndex = attributes["NORMAL"].get<size_t>();
		normalAccessor = GetAccessorInfo(doc, normalAccessorIndex);
		if (normalAccessor.count != vertexCount || NumComponentsForType(normalAccessor.type) != 3) {
			throw std::runtime_error("NORMAL accessor size/type mismatch");
		}
		hasNormals = true;
	}

	bool hasTexcoords = false;
	size_t texcoordAccessorIndex = 0;
	AccessorInfo texcoordAccessor;
	if (attributes.contains("TEXCOORD_0")) {
		texcoordAccessorIndex = attributes["TEXCOORD_0"].get<size_t>();
		texcoordAccessor = GetAccessorInfo(doc, texcoordAccessorIndex);
		if (texcoordAccessor.count != vertexCount || NumComponentsForType(texcoordAccessor.type) != 2) {
			throw std::runtime_error("TEXCOORD_0 accessor size/type mismatch");
		}
		hasTexcoords = true;
	}

	bool hasColors = false;
	size_t colorAccessorIndex = 0;
	AccessorInfo colorAccessor;
	if (attributes.contains("COLOR_0")) {
		colorAccessorIndex = attributes["COLOR_0"].get<size_t>();
		colorAccessor = GetAccessorInfo(doc, colorAccessorIndex);
		const size_t colorComponents = NumComponentsForType(colorAccessor.type);
		if (colorAccessor.count != vertexCount || (colorComponents != 3 && colorComponents != 4)) {
			throw std::runtime_error("COLOR_0 accessor size/type mismatch");
		}
		hasColors = true;
	}

	const bool hasJointIndices = attributes.contains("JOINTS_0");
	const bool hasJointWeights = attributes.contains("WEIGHTS_0");
	if (hasJointIndices != hasJointWeights) {
		throw std::runtime_error("glTF primitive skinning requires both JOINTS_0 and WEIGHTS_0");
	}
	const bool hasJointIndices1 = attributes.contains("JOINTS_1");
	const bool hasJointWeights1 = attributes.contains("WEIGHTS_1");
	if (hasJointIndices1 != hasJointWeights1) {
		throw std::runtime_error("glTF primitive skinning requires both JOINTS_1 and WEIGHTS_1 when using secondary influences");
	}

	bool hasSkinning = false;
	size_t jointAccessorIndex = 0;
	size_t weightAccessorIndex = 0;
	size_t jointAccessorIndex1 = 0;
	size_t weightAccessorIndex1 = 0;
	AccessorInfo jointAccessor;
	AccessorInfo weightAccessor;
	AccessorInfo jointAccessor1;
	AccessorInfo weightAccessor1;
	if (hasJointIndices && hasJointWeights) {
		jointAccessorIndex = attributes["JOINTS_0"].get<size_t>();
		weightAccessorIndex = attributes["WEIGHTS_0"].get<size_t>();
		jointAccessor = GetAccessorInfo(doc, jointAccessorIndex);
		weightAccessor = GetAccessorInfo(doc, weightAccessorIndex);
		if (jointAccessor.count != vertexCount || weightAccessor.count != vertexCount) {
			throw std::runtime_error("glTF skinning accessor count mismatch");
		}
		if (NumComponentsForType(jointAccessor.type) != 4 || NumComponentsForType(weightAccessor.type) != 4) {
			throw std::runtime_error("glTF JOINTS_0 and WEIGHTS_0 accessors must be VEC4");
		}
		if (jointAccessor.componentType != 5121 && jointAccessor.componentType != 5123) {
			throw std::runtime_error("glTF JOINTS_0 must use UNSIGNED_BYTE or UNSIGNED_SHORT");
		}
		hasSkinning = true;
	}

	if (hasJointIndices1 && hasJointWeights1) {
		jointAccessorIndex1 = attributes["JOINTS_1"].get<size_t>();
		weightAccessorIndex1 = attributes["WEIGHTS_1"].get<size_t>();
		jointAccessor1 = GetAccessorInfo(doc, jointAccessorIndex1);
		weightAccessor1 = GetAccessorInfo(doc, weightAccessorIndex1);
		if (jointAccessor1.count != vertexCount || weightAccessor1.count != vertexCount) {
			throw std::runtime_error("glTF secondary skinning accessor count mismatch");
		}
		if (NumComponentsForType(jointAccessor1.type) != 4 || NumComponentsForType(weightAccessor1.type) != 4) {
			throw std::runtime_error("glTF JOINTS_1 and WEIGHTS_1 accessors must be VEC4");
		}
		if (jointAccessor1.componentType != 5121 && jointAccessor1.componentType != 5123) {
			throw std::runtime_error("glTF JOINTS_1 must use UNSIGNED_BYTE or UNSIGNED_SHORT");
		}
	}

    std::map<uint32_t, size_t> texcoordAccessorIndices;
    uint32_t maxTexcoordSetIndex = 0;
    for (auto it = attributes.begin(); it != attributes.end(); ++it) {
        const std::string& attributeName = it.key();
        if (attributeName.rfind("TEXCOORD_", 0) != 0) {
            continue;
        }

        const uint32_t setIndex = TexcoordSetIndex(attributeName);
        texcoordAccessorIndices.emplace(setIndex, it.value().get<size_t>());
        maxTexcoordSetIndex = std::max(maxTexcoordSetIndex, setIndex);
    }

	const GlTFGeometryExtractor::PrimitiveFormat format =
		GlTFGeometryExtractor::DescribePrimitiveFormat(doc.gltf, doc.sourceIdentifier, meshIndex, primitiveIndex, doc.sourcePath);
	const unsigned int meshFlags = format.vertexFlags;
	const unsigned int vertexSize = format.vertexSize;
	const unsigned int skinningVertexSize = format.skinningVertexSize;
	org::clod::CLodCacheLoader::MeshCacheIdentity cacheIdentity = format.identity;
	const bool doubleSidedVoxelSourceNormals = cacheIdentity.doubleSidedVoxelSourceNormals;

	auto prebuiltData = org::clod::CLodCacheLoader::TryLoadPrebuilt(cacheIdentity);
	if (outCacheHit) *outCacheHit = prebuiltData.has_value();
	if (!prebuiltData.has_value() && cacheOnly) return std::nullopt;

	org::clod::ClusterLODBuilderSettings builderSettings = org::clod::GetDefaultBuilderSettings(cacheIdentity.sourceIdentifier);
	builderSettings.doubleSidedVoxelSourceNormals = doubleSidedVoxelSourceNormals;
	MeshIngestBuilder ingest(vertexSize, skinningVertexSize, meshFlags, builderSettings);
	if (cacheIdentity.appearanceHash != 0u && !prebuiltData.has_value()) {
		// Stage 6: the material the colour-weighted texture term reads (its hash is already in the identity).
		ingest.SetMaterialAppearance(DescribePrimitiveAppearance(doc.gltf, doc.sourcePath, meshIndex, primitiveIndex));
	}
	if (!prebuiltData.has_value()) {
		ingest.SetCoverageMaterial(DescribePrimitiveCoverage(doc.gltf, doc.sourceIdentifier, doc.sourcePath, meshIndex, primitiveIndex, doubleSidedVoxelSourceNormals));
	}
    std::vector<MeshUvSetData> uvSets;
    const bool hasAttributeSets = !format.uvSetNames.empty();
    if (hasAttributeSets && prebuiltData.has_value()) {
        // A cached mesh's UVs are in its CLod pages. The sets are named so the mesh knows how many there are, and which
        // named attribute set is which (OP8.3); their values only feed estimates made from source geometry, which a cached
        // mesh does not keep.
        uvSets.resize(format.uvSetNames.size());
        for (size_t setIndex = 0; setIndex < format.uvSetNames.size(); ++setIndex) {
            uvSets[setIndex].name = format.uvSetNames[setIndex];
        }
    }
    else if (hasAttributeSets) {
        uvSets.resize(static_cast<size_t>(maxTexcoordSetIndex) + 1u);
        for (uint32_t setIndex = 0; setIndex <= maxTexcoordSetIndex; ++setIndex) {
            uvSets[setIndex].name = "TEXCOORD_" + std::to_string(setIndex);
            uvSets[setIndex].values.assign(vertexCount, XMFLOAT2(0.0f, 0.0f));
        }

        for (const auto& [setIndex, accessorIndex] : texcoordAccessorIndices) {
            const AccessorInfo accessor = GetAccessorInfo(doc, accessorIndex);
            if (accessor.count != vertexCount || NumComponentsForType(accessor.type) != 2) {
                throw std::runtime_error("TEXCOORD accessor size/type mismatch");
            }

            constexpr size_t kUvChunkSize = 32768;
            for (size_t firstVertex = 0; firstVertex < vertexCount; firstVertex += kUvChunkSize) {
                const size_t chunkVertexCount = std::min(kUvChunkSize, vertexCount - firstVertex);
                size_t stride = 0;
                size_t components = 0;
                int componentType = 0;
                const auto uvBytes = ReadAccessorRawWindow(doc, accessorIndex, firstVertex, chunkVertexCount, &stride, &components, &componentType);
                const size_t componentBytes = BytesPerComponent(componentType);

                for (size_t i = 0; i < chunkVertexCount; ++i) {
                    const size_t uvBase = i * stride;
                    uvSets[setIndex].values[firstVertex + i] = XMFLOAT2(
                        static_cast<float>(ReadComponentAsDouble(uvBytes, componentType, uvBase + componentBytes * 0, accessor.normalized)),
                        static_cast<float>(ReadComponentAsDouble(uvBytes, componentType, uvBase + componentBytes * 1, accessor.normalized)));
                }
            }
        }

        // The named attribute sets (OP8.3): one or two components each, after the UV sets.
        for (const NamedAttributeSet& named : NamedAttributeSets(doc.gltf, attributes)) {
            const AccessorInfo accessor = GetAccessorInfo(doc, named.accessor);
            if (accessor.count != vertexCount) {
                throw std::runtime_error("glTF attribute _" + named.name + " accessor count mismatch");
            }
            MeshUvSetData set;
            set.name = named.name;
            set.components = named.components;
            set.values.assign(vertexCount, XMFLOAT2(0.0f, 0.0f));
            constexpr size_t kChunkSize = 32768;
            for (size_t firstVertex = 0; firstVertex < vertexCount; firstVertex += kChunkSize) {
                const size_t chunkVertexCount = std::min(kChunkSize, vertexCount - firstVertex);
                size_t stride = 0;
                size_t components = 0;
                int componentType = 0;
                const auto bytes = ReadAccessorRawWindow(doc, named.accessor, firstVertex, chunkVertexCount, &stride, &components, &componentType);
                const size_t componentBytes = BytesPerComponent(componentType);
                for (size_t i = 0; i < chunkVertexCount; ++i) {
                    const size_t base = i * stride;
                    const float x = static_cast<float>(ReadComponentAsDouble(bytes, componentType, base, accessor.normalized));
                    const float y = named.components > 1u
                        ? static_cast<float>(ReadComponentAsDouble(bytes, componentType, base + componentBytes, accessor.normalized))
                        : 0.0f;
                    set.values[firstVertex + i] = XMFLOAT2(x, y);
                }
            }
            uvSets.push_back(std::move(set));
        }
    }
    ingest.SetAttributeSets(std::move(uvSets));
	// Extensions/MeshCollisionProxy.h: a plugin asked for this source's collision proxy. On a cache hit the source is read
	// for the proxy alone and dropped again below.
	const std::uint32_t collisionProxyTriangles = br::extensions::MeshCollisionProxyRequest(doc.sourcePath.generic_string());
	if (prebuiltData.has_value() && collisionProxyTriangles == 0u) {
		return MeshPreprocessResult(std::move(ingest), std::move(cacheIdentity), std::move(prebuiltData));
	}

	// Read indices early (needed for smooth normal generation and ingest)
	std::vector<uint32_t> allIndices = ReadAllIndices(doc, primitive, vertexCount);

	// Generate smooth normals when the primitive lacks a NORMAL attribute
	std::vector<XMFLOAT3> generatedNormals;
	if (!hasNormals) {
		generatedNormals = ComputeSmoothNormals(doc, positionAccessorIndex, vertexCount, allIndices);
		spdlog::info("glTF: Generated smooth normals for mesh {} primitive {} ({} vertices)",
			meshIndex, primitiveIndex, vertexCount);
	}

	ingest.ReserveVertices(vertexCount);

	constexpr size_t kVertexChunkSize = 32768;
	bool warnedZeroWeightVertex = false;
	for (size_t firstVertex = 0; firstVertex < vertexCount; firstVertex += kVertexChunkSize) {
		const size_t chunkVertexCount = std::min(kVertexChunkSize, vertexCount - firstVertex);

		size_t positionStride = 0;
		size_t positionComponents = 0;
		int positionComponentType = 0;
		const auto positionBytes = ReadAccessorRawWindow(doc, positionAccessorIndex, firstVertex, chunkVertexCount, &positionStride, &positionComponents, &positionComponentType);
		const size_t positionComponentBytes = BytesPerComponent(positionComponentType);

		size_t normalStride = 0;
		size_t normalComponents = 0;
		int normalComponentType = 0;
		std::vector<uint8_t> normalBytes;
		size_t normalComponentBytes = 0;
		if (hasNormals) {
			normalBytes = ReadAccessorRawWindow(doc, normalAccessorIndex, firstVertex, chunkVertexCount, &normalStride, &normalComponents, &normalComponentType);
			normalComponentBytes = BytesPerComponent(normalComponentType);
		}

		size_t texcoordStride = 0;
		size_t texcoordComponents = 0;
		int texcoordComponentType = 0;
		std::vector<uint8_t> texcoordBytes;
		size_t texcoordComponentBytes = 0;
		if (hasTexcoords) {
			texcoordBytes = ReadAccessorRawWindow(doc, texcoordAccessorIndex, firstVertex, chunkVertexCount, &texcoordStride, &texcoordComponents, &texcoordComponentType);
			texcoordComponentBytes = BytesPerComponent(texcoordComponentType);
		}

		size_t colorStride = 0;
		size_t colorComponents = 0;
		int colorComponentType = 0;
		std::vector<uint8_t> colorBytes;
		size_t colorComponentBytes = 0;
		if (hasColors) {
			colorBytes = ReadAccessorRawWindow(doc, colorAccessorIndex, firstVertex, chunkVertexCount, &colorStride, &colorComponents, &colorComponentType);
			colorComponentBytes = BytesPerComponent(colorComponentType);
		}

		size_t jointStride = 0;
		size_t jointComponents = 0;
		int jointComponentType = 0;
		std::vector<uint8_t> jointBytes;
		size_t jointComponentBytes = 0;
		size_t jointStride1 = 0;
		size_t jointComponents1 = 0;
		int jointComponentType1 = 0;
		std::vector<uint8_t> jointBytes1;
		size_t jointComponentBytes1 = 0;
		if (hasSkinning) {
			jointBytes = ReadAccessorRawWindow(doc, jointAccessorIndex, firstVertex, chunkVertexCount, &jointStride, &jointComponents, &jointComponentType);
			jointComponentBytes = BytesPerComponent(jointComponentType);
			if (hasJointIndices1 && hasJointWeights1) {
				jointBytes1 = ReadAccessorRawWindow(doc, jointAccessorIndex1, firstVertex, chunkVertexCount, &jointStride1, &jointComponents1, &jointComponentType1);
				jointComponentBytes1 = BytesPerComponent(jointComponentType1);
			}
		}

		size_t weightStride = 0;
		size_t weightComponents = 0;
		int weightComponentType = 0;
		std::vector<uint8_t> weightBytes;
		size_t weightComponentBytes = 0;
		size_t weightStride1 = 0;
		size_t weightComponents1 = 0;
		int weightComponentType1 = 0;
		std::vector<uint8_t> weightBytes1;
		size_t weightComponentBytes1 = 0;
		if (hasSkinning) {
			weightBytes = ReadAccessorRawWindow(doc, weightAccessorIndex, firstVertex, chunkVertexCount, &weightStride, &weightComponents, &weightComponentType);
			weightComponentBytes = BytesPerComponent(weightComponentType);
			if (hasJointIndices1 && hasJointWeights1) {
				weightBytes1 = ReadAccessorRawWindow(doc, weightAccessorIndex1, firstVertex, chunkVertexCount, &weightStride1, &weightComponents1, &weightComponentType1);
				weightComponentBytes1 = BytesPerComponent(weightComponentType1);
			}
		}

		for (size_t i = 0; i < chunkVertexCount; ++i) {
			const size_t positionBase = i * positionStride;
			const XMFLOAT3 pos(
				static_cast<float>(ReadComponentAsDouble(positionBytes, positionComponentType, positionBase + positionComponentBytes * 0, positionAccessor.normalized)),
				static_cast<float>(ReadComponentAsDouble(positionBytes, positionComponentType, positionBase + positionComponentBytes * 1, positionAccessor.normalized)),
				static_cast<float>(ReadComponentAsDouble(positionBytes, positionComponentType, positionBase + positionComponentBytes * 2, positionAccessor.normalized)));

			XMFLOAT3 normal;
			if (hasNormals) {
				const size_t normalBase = i * normalStride;
				normal = XMFLOAT3(
					static_cast<float>(ReadComponentAsDouble(normalBytes, normalComponentType, normalBase + normalComponentBytes * 0, normalAccessor.normalized)),
					static_cast<float>(ReadComponentAsDouble(normalBytes, normalComponentType, normalBase + normalComponentBytes * 1, normalAccessor.normalized)),
					static_cast<float>(ReadComponentAsDouble(normalBytes, normalComponentType, normalBase + normalComponentBytes * 2, normalAccessor.normalized))
				);
			}
			else {
				normal = generatedNormals[firstVertex + i];
			}

			std::array<std::byte, MeshVertexLayout::MaxVertexSize> packedVertex{};
			std::memcpy(packedVertex.data(), &pos, sizeof(XMFLOAT3));
			std::memcpy(packedVertex.data() + MeshVertexLayout::NormalOffset, &normal, sizeof(XMFLOAT3));

			if (hasTexcoords) {
				const size_t texcoordBase = i * texcoordStride;
				const XMFLOAT2 uv(
					static_cast<float>(ReadComponentAsDouble(texcoordBytes, texcoordComponentType, texcoordBase + texcoordComponentBytes * 0, texcoordAccessor.normalized)),
					static_cast<float>(ReadComponentAsDouble(texcoordBytes, texcoordComponentType, texcoordBase + texcoordComponentBytes * 1, texcoordAccessor.normalized))
				);
				std::memcpy(packedVertex.data() + MeshVertexLayout::TexcoordOffset(meshFlags), &uv, sizeof(XMFLOAT2));
			}

			if (hasColors) {
				const size_t colorBase = i * colorStride;
				const XMFLOAT4 color(
					static_cast<float>(ReadComponentAsDouble(colorBytes, colorComponentType, colorBase + colorComponentBytes * 0, colorAccessor.normalized)),
					static_cast<float>(ReadComponentAsDouble(colorBytes, colorComponentType, colorBase + colorComponentBytes * 1, colorAccessor.normalized)),
					static_cast<float>(ReadComponentAsDouble(colorBytes, colorComponentType, colorBase + colorComponentBytes * 2, colorAccessor.normalized)),
					colorComponents == 4u ? static_cast<float>(ReadComponentAsDouble(colorBytes, colorComponentType, colorBase + colorComponentBytes * 3, colorAccessor.normalized)) : 1.0f
				);
				std::memcpy(packedVertex.data() + MeshVertexLayout::ColorOffset(meshFlags), &color, sizeof(color));
			}

			ingest.AppendVertexBytes(packedVertex.data(), vertexSize);

			if (hasSkinning) {
				const size_t jointBase = i * jointStride;
				const size_t weightBase = i * weightStride;
				const size_t jointBase1 = i * jointStride1;
				const size_t weightBase1 = i * weightStride1;

				uint32_t joints[8] = {};
				float weights[8] = {};
				float weightSum = 0.0f;
				for (size_t componentIndex = 0; componentIndex < 4; ++componentIndex) {
					joints[componentIndex] = static_cast<uint32_t>(ReadComponentAsDouble(
						jointBytes,
						jointComponentType,
						jointBase + jointComponentBytes * componentIndex,
						jointAccessor.normalized));
					weights[componentIndex] = static_cast<float>(ReadComponentAsDouble(
						weightBytes,
						weightComponentType,
						weightBase + weightComponentBytes * componentIndex,
						weightAccessor.normalized));
					weightSum += weights[componentIndex];
				}
				if (hasJointIndices1 && hasJointWeights1) {
					for (size_t componentIndex = 0; componentIndex < 4; ++componentIndex) {
						joints[componentIndex + 4] = static_cast<uint32_t>(ReadComponentAsDouble(
							jointBytes1,
							jointComponentType1,
							jointBase1 + jointComponentBytes1 * componentIndex,
							jointAccessor1.normalized));
						weights[componentIndex + 4] = static_cast<float>(ReadComponentAsDouble(
							weightBytes1,
							weightComponentType1,
							weightBase1 + weightComponentBytes1 * componentIndex,
							weightAccessor1.normalized));
						weightSum += weights[componentIndex + 4];
					}
				}

				if (weightSum > 0.0f) {
					const float invWeightSum = 1.0f / weightSum;
					for (float& weight : weights) {
						weight *= invWeightSum;
					}
				}
				else {
					if (!warnedZeroWeightVertex) {
						spdlog::warn("glTF mesh {} primitive {} has vertices with zero total skin weight; defaulting the first weight to 1", meshIndex, primitiveIndex);
						warnedZeroWeightVertex = true;
					}
					weights[0] = 1.0f;
				}

				PackedSkinningInfluences packedInfluences;
				packedInfluences.joints0 = XMUINT4(joints[0], joints[1], joints[2], joints[3]);
				packedInfluences.joints1 = XMUINT4(joints[4], joints[5], joints[6], joints[7]);
				packedInfluences.weights0 = XMFLOAT4(weights[0], weights[1], weights[2], weights[3]);
				packedInfluences.weights1 = XMFLOAT4(weights[4], weights[5], weights[6], weights[7]);

				std::array<std::byte, sizeof(XMFLOAT3) + sizeof(XMFLOAT3) + sizeof(PackedSkinningInfluences)> packedSkinningVertex{};
				std::memcpy(packedSkinningVertex.data(), &pos, sizeof(XMFLOAT3));
				size_t skinningOffset = sizeof(XMFLOAT3);
				std::memcpy(packedSkinningVertex.data() + skinningOffset, &normal, sizeof(XMFLOAT3));
				skinningOffset += sizeof(XMFLOAT3);
				std::memcpy(packedSkinningVertex.data() + skinningOffset, &packedInfluences, sizeof(PackedSkinningInfluences));
				ingest.AppendSkinningVertexBytes(packedSkinningVertex.data(), skinningVertexSize);
			}
		}
	}

	ingest.ReserveIndices(allIndices.size());
	ingest.AppendIndices(allIndices.data(), allIndices.size());

	if (collisionProxyTriangles != 0u) {
		const auto& vertices = ingest.GetVertices();
		const auto& skinning = ingest.GetSkinningVertices();
		ingest.SetCollisionProxy(br::extensions::MakeMeshCollisionProxy(vertices.data(), vertices.size() / vertexSize, vertexSize,
			skinning.empty() ? nullptr : skinning.data(), skinningVertexSize, allIndices.data(), allIndices.size(), collisionProxyTriangles,
			doc.sourcePath.generic_string()));
		if (prebuiltData.has_value()) {
			ingest.ReleaseSourceGeometry();
			return MeshPreprocessResult(std::move(ingest), std::move(cacheIdentity), std::move(prebuiltData));
		}
	}

	if (!prebuiltData.has_value()) {
		org::clod::ClusterLODPrebuildArtifacts artifacts = ingest.BuildClusterLODArtifacts();
		org::clod::ClusterLODPrebuiltData savedPrebuiltData;

		const bool cacheSaved = org::clod::CLodCacheLoader::SavePrebuiltLocked(cacheIdentity, artifacts.prebuiltData, artifacts.cacheBuildData.AsPayload(), &savedPrebuiltData);
		if (!cacheSaved) {
			spdlog::warn("Failed to save CLOD cache for {} (mesh {}, primitive {})", doc.sourceIdentifier, meshIndex, primitiveIndex);
			prebuiltData = std::move(artifacts.prebuiltData);
		}
		else {
			auto diskBackedPrebuilt = org::clod::CLodCacheLoader::TryLoadPrebuilt(cacheIdentity);
			if (diskBackedPrebuilt.has_value()) {
				prebuiltData = std::move(diskBackedPrebuilt);
			}
			else {
				spdlog::warn("Immediate CLOD cache reload missed after save for {} (mesh {}, primitive {}); using saved disk metadata directly.", doc.sourceIdentifier, meshIndex, primitiveIndex);
				prebuiltData = std::move(savedPrebuiltData);
			}
		}
	}

	return MeshPreprocessResult(std::move(ingest), std::move(cacheIdentity), std::move(prebuiltData));
}

}

// Public API

namespace GlTFGeometryExtractor {

PrimitiveFormat DescribePrimitiveFormat(const json& gltf, const std::string& sourceIdentifier, size_t meshIndex, size_t primitiveIndex) {
	const json& primitive = gltf.at("meshes").at(meshIndex).at("primitives").at(primitiveIndex);
	static const json noAttributes = json::object();
	const json& attributes = primitive.contains("attributes") ? primitive["attributes"] : noAttributes;
	PrimitiveFormat format;
	format.vertexFlags = VertexFlags::VERTEX_NORMALS; // Always present: authored or generated
	if (attributes.contains("TEXCOORD_0")) format.vertexFlags |= VertexFlags::VERTEX_TEXCOORDS;
	if (attributes.contains("COLOR_0")) format.vertexFlags |= VertexFlags::VERTEX_COLORS;
	const bool hasSkinning = attributes.contains("JOINTS_0") && attributes.contains("WEIGHTS_0");
	if (hasSkinning) format.vertexFlags |= VertexFlags::VERTEX_SKINNED;
	format.vertexSize = static_cast<uint8_t>(MeshVertexLayout::VertexSize(format.vertexFlags));
	format.skinningVertexSize = hasSkinning
		? static_cast<unsigned int>(sizeof(XMFLOAT3) + sizeof(XMFLOAT3) + sizeof(PackedSkinningInfluences))
		: 0u;
	for (auto it = attributes.begin(); it != attributes.end(); ++it) {
		if (it.key().rfind("TEXCOORD_", 0) != 0) continue;
		const uint32_t setIndex = TexcoordSetIndex(it.key());
		format.uvSetCount = (std::max)(format.uvSetCount, setIndex + 1u);
	}
	const std::vector<NamedAttributeSet> namedSets = NamedAttributeSets(gltf, attributes);
	if (!namedSets.empty()) format.uvSetCount = (std::max)(format.uvSetCount, 1u);
	for (uint32_t set = 0; set < format.uvSetCount; ++set) format.uvSetNames.push_back("TEXCOORD_" + std::to_string(set));
	// Named attribute sets follow (OP8.3). They change what the CLod pages hold, so they name the cache entry.
	std::string attributeNames;
	for (const NamedAttributeSet& set : namedSets) {
		format.uvSetNames.push_back(set.name);
		attributeNames += (attributeNames.empty() ? "" : ",") + set.name;
	}
	format.uvSetCount = static_cast<std::uint32_t>(format.uvSetNames.size());

	format.identity.sourceIdentifier = sourceIdentifier;
	format.identity.primPath = "/glTF/Mesh/" + std::to_string(meshIndex) + "/Primitive/" + std::to_string(primitiveIndex);
	if (!attributeNames.empty()) format.identity.primPath += "/Attributes/" + attributeNames;
	// A mesh with vertex alpha has its own cache entry: entries built before the alpha was read hold 1.
	if (attributes.contains("COLOR_0") && gltf.contains("accessors") && gltf["accessors"].at(attributes["COLOR_0"].get<size_t>()).value("type", "") == "VEC4") {
		format.identity.primPath += "/ColorAlpha";
	}
	format.identity.subsetName = "";
	if (primitive.contains("material") && gltf.contains("materials")) {
		const size_t materialIndex = primitive["material"].get<size_t>();
		if (materialIndex < gltf["materials"].size()) {
			format.identity.doubleSidedVoxelSourceNormals = gltf["materials"][materialIndex].value("doubleSided", false);
		}
	}
	return format;
}

PrimitiveFormat DescribePrimitiveFormat(const json& gltf, const std::string& sourceIdentifier, size_t meshIndex, size_t primitiveIndex,
	const std::filesystem::path& sourcePath) {
	PrimitiveFormat format = DescribePrimitiveFormat(gltf, sourceIdentifier, meshIndex, primitiveIndex);
	if (!sourcePath.empty() && TextureColorActiveFor(sourceIdentifier)) {
		format.identity.appearanceHash = DescribePrimitiveAppearance(gltf, sourcePath, meshIndex, primitiveIndex)->contentHash;
	}
	if (!sourcePath.empty()) {
		if (const auto coverage = DescribePrimitiveCoverage(gltf, sourceIdentifier, sourcePath, meshIndex, primitiveIndex, format.identity.doubleSidedVoxelSourceNormals)) {
			format.identity.primPath += "/AlphaCoverage/" + coverage->identity;
		}
	}
	return format;
}

bool IsSupportedRequiredExtension(std::string_view extension) {
	return extension == "EXT_meshopt_compression" ||
		extension == "EXT_mesh_gpu_instancing" ||
		extension == "KHR_mesh_quantization" ||
		extension == "KHR_texture_basisu" ||
		extension == "KHR_texture_transform" ||
		extension == "KHR_materials_clearcoat" ||
		extension == "KHR_materials_emissive_strength" ||
		extension == "KHR_materials_unlit";
}

ExtractionResult ExtractAll(const std::string& filePath, const ExtractOptions& options) {
	ParsedDocument doc = ParseDocument(filePath);
	LogDeclaredExtensions(doc.gltf, filePath);
	if (doc.gltf.contains("extensionsRequired") && doc.gltf["extensionsRequired"].is_array()) {
		for (const auto& extension : doc.gltf["extensionsRequired"]) {
			if (extension.is_string() && !IsSupportedRequiredExtension(extension.get<std::string>())) {
				throw std::runtime_error("glTF requires extension " + extension.get<std::string>() + ", which this importer does not read: " + filePath);
			}
		}
	}

	if (!options.expectedSourceIdentifier.empty() && options.expectedSourceIdentifier != doc.sourceIdentifier) {
		spdlog::warn("glTF {} is {} but its scene cache was built from {}: the file changed, and every primitive will be rebuilt. "
			"Rerun CLodCacheTool for this scene.", filePath, doc.sourceIdentifier, options.expectedSourceIdentifier);
	}

	ExtractionResult result;
	result.sourceIdentifier = doc.sourceIdentifier;
	result.gltf = doc.gltf;

	if (!doc.gltf.contains("meshes")) {
		return result;
	}

	struct PrimitiveWorkItem {
		size_t meshIndex = 0;
		size_t primitiveIndex = 0;
		const json* primitive = nullptr;
		uint64_t triangles = 0;
		uint64_t vertices = 0;
		std::vector<size_t> compressedViews;
	};

	const auto& meshArray = doc.gltf["meshes"];
	const json noAccessors = json::array();
	const json& accessors = doc.gltf.contains("accessors") ? doc.gltf["accessors"] : noAccessors;
	std::vector<PrimitiveWorkItem> workItems;
	std::vector<std::vector<std::optional<MeshPreprocessResult>>> preprocessed;
	preprocessed.resize(meshArray.size());

	auto accessorView = [&](size_t accessorIndex) -> std::optional<size_t> {
		if (accessorIndex >= accessors.size() || !accessors[accessorIndex].contains("bufferView")) return std::nullopt;
		return accessors[accessorIndex]["bufferView"].get<size_t>();
	};
	auto accessorCount = [&](size_t accessorIndex) -> uint64_t {
		return accessorIndex < accessors.size() ? accessors[accessorIndex].value<uint64_t>("count", 0) : 0;
	};

	for (size_t meshIndex = 0; meshIndex < meshArray.size(); ++meshIndex) {
		const auto& mesh = meshArray[meshIndex];
		if (!mesh.contains("primitives")) {
			continue;
		}
		if (options.skipMesh && options.skipMesh(meshIndex, mesh.value("name", std::string()))) {
			continue;
		}

		const auto& primitiveArray = mesh["primitives"];
		preprocessed[meshIndex].resize(primitiveArray.size());

		for (size_t primitiveIndex = 0; primitiveIndex < primitiveArray.size(); ++primitiveIndex) {
			const json& primitive = primitiveArray[primitiveIndex];
			PrimitiveWorkItem item;
			item.meshIndex = meshIndex;
			item.primitiveIndex = primitiveIndex;
			item.primitive = &primitive;
			std::vector<size_t> accessorIndices;
			if (primitive.contains("attributes")) {
				for (const auto& attribute : primitive["attributes"].items()) accessorIndices.push_back(attribute.value().get<size_t>());
			}
			if (primitive.contains("indices")) {
				const size_t indices = primitive["indices"].get<size_t>();
				accessorIndices.push_back(indices);
				item.triangles = accessorCount(indices) / 3u;
			}
			else if (primitive.contains("attributes") && primitive["attributes"].contains("POSITION")) {
				item.triangles = accessorCount(primitive["attributes"]["POSITION"].get<size_t>()) / 3u;
			}
			if (primitive.contains("attributes") && primitive["attributes"].contains("POSITION")) {
				item.vertices = accessorCount(primitive["attributes"]["POSITION"].get<size_t>());
			}
			if (doc.hasMeshoptCompression) {
				for (const size_t accessorIndex : accessorIndices) {
					const auto view = accessorView(accessorIndex);
					if (view && IsMeshoptCompressedView(doc.gltf, *view) &&
						std::find(item.compressedViews.begin(), item.compressedViews.end(), *view) == item.compressedViews.end()) {
						item.compressedViews.push_back(*view);
						++doc.pendingViewUsers[*view];
					}
				}
			}
			workItems.push_back(std::move(item));
		}
	}

	std::mutex failureMutex;
	std::exception_ptr firstFailure;
	// Primitives that ran out of memory while others were building: retried alone once everything else is done, so one
	// allocation failure does not cascade into every primitive building beside it.
	std::vector<size_t> outOfMemory;
	// Set by an allocation failure: nothing more is admitted until the primitives still building have finished.
	std::atomic<bool> draining = false;
	constexpr uint64_t kIdleDecodedViewBytes = 4ull << 30;
	// Called with the view mutex held.
	auto releaseView = [&](size_t view, bool finished) {
		if (finished && --doc.pendingViewUsers[view] == 0) {
			--doc.activeViewUsers[view];
			auto idle = doc.idleSequence.find(view);
			if (idle != doc.idleSequence.end()) {
				doc.idleViews.erase(idle->second);
				doc.idleSequence.erase(idle);
			}
			doc.decompressedBufferViews.erase(view);
			return;
		}
		if (--doc.activeViewUsers[view] != 0) return;
		auto decoded = doc.decompressedBufferViews.find(view);
		if (decoded == doc.decompressedBufferViews.end()) return;
		doc.idleViews.emplace(doc.nextIdleSequence, view);
		doc.idleSequence[view] = doc.nextIdleSequence++;
		doc.idleViewBytes += decoded->second.size;
		while (doc.idleViewBytes > kIdleDecodedViewBytes && !doc.idleViews.empty()) {
			const size_t oldest = doc.idleViews.begin()->second;
			doc.idleViews.erase(doc.idleViews.begin());
			doc.idleSequence.erase(oldest);
			auto evicted = doc.decompressedBufferViews.find(oldest);
			if (evicted != doc.decompressedBufferViews.end()) {
				doc.idleViewBytes -= evicted->second.size;
				doc.decompressedBufferViews.erase(evicted);
			}
		}
	};
	auto runItem = [&](size_t workIndex, bool retryOutOfMemory) {
		const PrimitiveWorkItem& workItem = workItems[workIndex];
		if (!workItem.compressedViews.empty()) {
			std::lock_guard lock(*doc.decompressedViewsMutex);
			for (const size_t view : workItem.compressedViews) {
				++doc.activeViewUsers[view];
				auto idle = doc.idleSequence.find(view);
				if (idle != doc.idleSequence.end()) {
					doc.idleViews.erase(idle->second);
					doc.idleSequence.erase(idle);
					auto decoded = doc.decompressedBufferViews.find(view);
					if (decoded != doc.decompressedBufferViews.end()) doc.idleViewBytes -= decoded->second.size;
				}
			}
		}
		PrimitiveOutcome outcome;
		outcome.meshIndex = workItem.meshIndex;
		outcome.primitiveIndex = workItem.primitiveIndex;
		outcome.triangles = workItem.triangles;
		const auto begin = std::chrono::steady_clock::now();
		try {
			bool hit = false;
			auto built = BuildPrimitivePreprocessData(doc, *workItem.primitive, workItem.meshIndex, workItem.primitiveIndex, options.cacheOnly, &hit);
			if (!built) {
				outcome.kind = PrimitiveOutcome::Kind::Missing;
			}
			else {
				outcome.kind = hit ? PrimitiveOutcome::Kind::Hit : PrimitiveOutcome::Kind::Built;
				if (options.onPrimitive) {
					options.onPrimitive(ExtractedPrimitive(workItem.meshIndex, workItem.primitiveIndex, std::move(*built)));
				}
				else {
					preprocessed[workItem.meshIndex][workItem.primitiveIndex] = std::move(built);
				}
			}
		}
		catch (const std::bad_alloc& error) {
			if (retryOutOfMemory) {
				spdlog::warn("glTF mesh {} primitive {} ({} triangles) ran out of memory ({}); it is retried alone at the end",
					workItem.meshIndex, workItem.primitiveIndex, workItem.triangles, error.what());
				draining = true;
				{
					std::lock_guard lock(failureMutex);
					outOfMemory.push_back(workIndex);
				}
				// Not finished: it runs again, so its views stay pending.
				if (!workItem.compressedViews.empty()) {
					std::lock_guard lock(*doc.decompressedViewsMutex);
					for (const size_t view : workItem.compressedViews) releaseView(view, false);
				}
				return;
			}
			outcome.kind = PrimitiveOutcome::Kind::Failed;
			outcome.error = error.what();
			if (!options.continueOnError) {
				std::lock_guard lock(failureMutex);
				if (!firstFailure) firstFailure = std::current_exception();
			}
		}
		catch (const std::exception& error) {
			outcome.kind = PrimitiveOutcome::Kind::Failed;
			outcome.error = error.what();
			if (!options.continueOnError) {
				std::lock_guard lock(failureMutex);
				if (!firstFailure) firstFailure = std::current_exception();
			}
		}
		outcome.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
		if (!workItem.compressedViews.empty()) {
			std::lock_guard lock(*doc.decompressedViewsMutex);
			for (const size_t view : workItem.compressedViews) releaseView(view, true);
		}
		if (options.onOutcome) options.onOutcome(outcome);
	};

	if (options.memoryBudgetBytes == 0) {
		TaskSchedulerManager::GetInstance().ParallelFor("GlTFGeometryExtractor::PreprocessPrimitives", workItems.size(),
			[&](size_t workIndex) { runItem(workIndex, true); });
	}
	else {
		// Largest first, so the biggest builds do not end up alone at the tail. A primitive is admitted while the admitted
		// ones fit the budget (the first one in any case); each one finishing admits what then fits. Admitted primitives
		// are tasks on the scheduler's workers, so their own ParallelFors share those workers instead of oversubscribing.
		std::vector<size_t> order(workItems.size());
		for (size_t i = 0; i < order.size(); ++i) order[i] = i;
		// Build time is about 2.1 us per triangle plus 4 us per vertex (Zorah, all cores busy): disconnected geometry,
		// with more vertices than triangles, costs twice as much per triangle and would otherwise start last.
		auto work = [&](size_t workIndex) { return workItems[workIndex].triangles + 2u * workItems[workIndex].vertices; };
		std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return work(a) > work(b); });
		std::vector<bool> taken(order.size(), false);
		size_t firstUntaken = 0;
		uint64_t admittedBytes = 0;
		size_t running = 0;
		std::mutex mutex;
		const size_t jobLimit = options.jobs != 0u ? options.jobs : SIZE_MAX;
		const size_t workerCount = (std::max)(1u, TaskSchedulerManager::GetInstance().WorkerCount() + 1u);
		auto cost = [&](size_t workIndex) { return workItems[workIndex].triangles * options.bytesPerTriangle; };
		// The estimate is checked against what the process really holds: nothing more is admitted while its private
		// bytes are over the budget, whatever the estimates say.
		auto overBudget = [&] {
			PROCESS_MEMORY_COUNTERS_EX counters{};
			counters.cb = sizeof(counters);
			return GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)) &&
				counters.PrivateUsage > options.memoryBudgetBytes;
		};

		std::function<void(const TaskSchedulerManager::SpawnFunction&)> admit = [&](const TaskSchedulerManager::SpawnFunction& spawn) {
			std::vector<size_t> admitted;
			{
				std::lock_guard lock(mutex);
				while (firstUntaken < order.size() && taken[firstUntaken]) ++firstUntaken;
				if (running == 0) draining = false;
				const bool memoryFull = running != 0 && firstUntaken < order.size() && (draining || overBudget());
				// A smaller primitive may overtake one that does not fit yet only while there are idle workers: letting
				// small ones keep the budget full starved the large ones until the end, where they ran alone.
				bool largerWaiting = false;
				for (size_t i = firstUntaken; i < order.size() && running < jobLimit && !memoryFull; ++i) {
					if (taken[i]) continue;
					const uint64_t itemCost = cost(order[i]);
					if (running != 0 && admittedBytes + itemCost > options.memoryBudgetBytes) {
						largerWaiting = true;
						continue;
					}
					if (largerWaiting && running >= workerCount) break;
					taken[i] = true;
					++running;
					admittedBytes += itemCost;
					result.peakAdmittedTriangles = (std::max)(result.peakAdmittedTriangles, admittedBytes / (std::max<uint64_t>)(1u, options.bytesPerTriangle));
					admitted.push_back(order[i]);
				}
			}
			for (const size_t workIndex : admitted) {
				spawn([&, workIndex] {
					runItem(workIndex, true);
					{
						std::lock_guard lock(mutex);
						admittedBytes -= cost(workIndex);
						--running;
					}
					admit(spawn);
				});
			}
		};
		TaskSchedulerManager::GetInstance().RunTaskGroup("GlTFGeometryExtractor::PreprocessPrimitives", admit);
	}

	// Each primitive that ran out of memory beside others, alone now that nothing else holds memory (its own ParallelFors still
	// use every worker). A second failure is final.
	std::sort(outOfMemory.begin(), outOfMemory.end());
	if (!outOfMemory.empty()) {
		spdlog::info("glTF: retrying {} primitive(s) that ran out of memory, one at a time", outOfMemory.size());
	}
	for (const size_t workIndex : outOfMemory) {
		runItem(workIndex, false);
	}

	if (firstFailure) std::rethrow_exception(firstFailure);

	if (options.onPrimitive) return result;
	for (const PrimitiveWorkItem& workItem : workItems) {
		auto& preprocessSlot = preprocessed[workItem.meshIndex][workItem.primitiveIndex];
		if (!preprocessSlot.has_value()) {
			if (options.cacheOnly || options.continueOnError) continue;
			throw std::runtime_error("Missing preprocessed primitive data");
		}

		result.primitives.emplace_back(
			workItem.meshIndex,
			workItem.primitiveIndex,
			std::move(preprocessSlot.value()));
	}

	return result;
}

} // namespace GlTFGeometryExtractor
