#pragma once

#include <string>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string_view>

namespace br::processed_texture_cache {

inline constexpr uint32_t kMagic = 0x45545850u; // 'PTXE'
inline constexpr uint32_t kVersion = 1u;
inline constexpr wchar_t kExtension[] = L".dstexcache";

enum HeaderFlags : uint32_t {
	FlagIsCubemap = 1u << 0,
	FlagIsArray = 1u << 1,
	FlagHasFullMipChain = 1u << 2,
	FlagIsBlockCompressed = 1u << 3,
};

// Where one subresource sits in a cache file. Files hold subresources as a D3D12 copy expects them, and
// this reproduces ID3D12Device::GetCopyableFootprints for 2D textures without a device, so tools with no
// GPU write the same bytes. Mip and array order are the caller's: pass subresources in D3D12 order.
struct SubresourcePlacement {
	uint64_t offset = 0;
	uint32_t rowPitch = 0;
	uint32_t rowCount = 0;
	uint32_t rowSize = 0;
};

// blockWidth and blockHeight are 1 for uncompressed formats, and blockBytes is then bytes per texel.
inline SubresourcePlacement PlaceSubresource(uint64_t endOfPrevious, uint32_t width, uint32_t height,
	uint32_t blockWidth, uint32_t blockHeight, uint32_t blockBytes) {
	constexpr uint64_t kPlacementAlignment = 512u;  // D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT
	constexpr uint32_t kPitchAlignment = 256u;      // D3D12_TEXTURE_DATA_PITCH_ALIGNMENT
	SubresourcePlacement placement{};
	placement.offset = (endOfPrevious + kPlacementAlignment - 1u) / kPlacementAlignment * kPlacementAlignment;
	placement.rowSize = (width + blockWidth - 1u) / blockWidth * blockBytes;
	placement.rowPitch = (placement.rowSize + kPitchAlignment - 1u) / kPitchAlignment * kPitchAlignment;
	placement.rowCount = (height + blockHeight - 1u) / blockHeight;
	return placement;
}

// The last row is not padded, as in GetCopyableFootprints.
inline uint64_t EndOfSubresource(const SubresourcePlacement& placement) {
	return placement.offset + uint64_t{ placement.rowPitch } * (placement.rowCount - 1u) + placement.rowSize;
}

#pragma pack(push, 1)
struct FileHeader {
	uint32_t magic = kMagic;
	uint32_t version = kVersion;
	uint32_t headerSize = sizeof(FileHeader);
	uint32_t flags = 0;
	uint32_t format = 0;
	uint32_t channels = 0;
	uint32_t baseWidth = 0;
	uint32_t baseHeight = 0;
	uint32_t mipLevels = 0;
	uint32_t arraySize = 0;
	uint32_t totalArraySlices = 0;
	uint32_t subresourceCount = 0;
	uint64_t dataOffset = sizeof(FileHeader);
	uint64_t dataSizeBytes = 0;
};
#pragma pack(pop)

// Ends a cache file: the hash (XXH3-128) of every byte before it. Files written before there was one end with the payload; the
// preprocessor's check adds it to them (VerifyFile). Readers that take only the payload need not know about it.
inline constexpr uint32_t kTrailerMagic = 0x43545850u; // 'PTXC'
struct FileTrailer {
	uint32_t magic = kTrailerMagic;
	uint32_t reserved = 0;
	uint64_t hashHigh = 0;
	uint64_t hashLow = 0;
};
static_assert(sizeof(FileTrailer) == 24);

[[nodiscard]] inline bool Valid(const FileHeader& header) {
	return header.magic == kMagic && header.version == kVersion && header.headerSize == sizeof(header) &&
		header.dataOffset >= sizeof(header) && header.dataSizeBytes != 0;
}

[[nodiscard]] inline bool Fits(const FileHeader& header, uint64_t fileSize) {
	return header.dataOffset <= fileSize && header.dataSizeBytes <= fileSize - header.dataOffset;
}

// The trailer of a file whose header and payload are `contents`.
[[nodiscard]] FileTrailer MakeTrailer(std::span<const std::byte> contents);

// A whole file's bytes against its checksum. NoChecksum: the sizes are right, and there is nothing to test the bytes with.
enum class FileState { Intact, NoChecksum, Damaged };
[[nodiscard]] FileState CheckFile(std::span<const std::byte> file);

// A reader that has the whole file in memory found it damaged: the texture must be built again.
struct DamagedFile : std::runtime_error {
	using std::runtime_error::runtime_error;
};

// For offline tools: whether a cache file is there and undamaged. Reads all of it, unless it was found intact before and has kept
// its size and write time since; BR_TEXTURE_CACHE_FULL_CHECK=1 has every file read once per run. A file with no checksum yet is
// given one, as it is. Any thread.
[[nodiscard]] bool VerifyFile(const std::wstring& path);

// Removes a damaged file, and its header from the index: neither may outlive a rebuild that fails.
void DiscardFile(const std::wstring& path);

// Writes which files VerifyFile found intact for the next run, as the process's static destructors do.
void SaveVerifiedFiles();

// How many files VerifyFile has read in this process.
[[nodiscard]] uint64_t VerifiedFileReads();

// A cache file's header, without opening the file if an earlier run read it. False, with `error`, when the file is missing, is
// another version's or is shorter than its header says: the caller builds it again. Any thread.
[[nodiscard]] bool ReadHeader(const std::wstring& path, FileHeader& header, std::string* error = nullptr);

// Takes a file's header out of the index: the file was damaged when it was read.
void ForgetHeader(const std::wstring& path);

// Writes the headers ReadHeader found this run to the index the next run reads, as the process's static destructors do. For a
// process that ends without them (br::runtime::EndProcess).
void SaveHeaderIndex();

inline bool HasFlag(const FileHeader& header, HeaderFlags flag) {
	return (header.flags & static_cast<uint32_t>(flag)) != 0;
}

inline bool IsConditionedCacheExtension(std::wstring_view extension) {
	return extension == kExtension;
}

}