// Readers of image and texture files, and two caches beside them: ReadImageHeader, the KTX2 and DDS mip providers, the processed
// textures' header index and BasicRHI's pipeline cache file.
//
// Properties and their reasons:
//  - ReadImageHeader (ImageHeader.h: "anything else is not known") reads no byte past the span, for any bytes and any extension;
//  - a mip provider (TexturePipeline.h: "nullopt: unreadable", "Throws or returns null on failure") gives subresources of exactly the
//    sizes its shape states, holding the file's own bytes, and asks for no more memory than the file can fill;
//  - ReadHeader (ProcessedTextureCache.h) reads an intact texture file's header whatever the index beside it holds, and the header it
//    gives satisfies the reader's own rules for a header read directly;
//  - the pipeline cache file (rhi_pipeline_cache.h: "a truncated or damaged file is rejected") loads what was written, or nothing.
// Mutation each would catch: a bounds check of offset + length in 64 bits that wraps; a mip chain laid out before the file's size is
// looked at; the payload's hash compared before the payload is read.

#include "pfiles_support.h"

#include <BasicRenderer/Assets/CachePaths.h>
#include <BasicRenderer/Assets/Texture.h>
#include <BasicRenderer/Assets/TexturePipeline.h>

#include "Assets/Import/ImageHeader.h"
#include "Assets/Textures/Cache/ProcessedTextureCache.h"

#include <rhi_pipeline_cache.h>

using namespace pfiles;

namespace {
// ---- Image headers ----

void Big32(Bytes& out, std::uint32_t value)
{
	for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<std::uint8_t>(value >> shift));
}

Bytes Png()
{
	Bytes out{ 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
	const auto chunk = [&](const char* name, const Bytes& data) { // no reader here checks a chunk's CRC
		Big32(out, static_cast<std::uint32_t>(data.size()));
		PutText(out, name);
		out.insert(out.end(), data.begin(), data.end());
		Big32(out, 0);
	};
	Bytes header;
	Big32(header, 16);
	Big32(header, 8);
	header.insert(header.end(), { 8, 2, 0, 0, 0 });
	chunk("IHDR", header);
	Bytes gamma;
	Big32(gamma, 45455);
	chunk("gAMA", gamma);
	chunk("sRGB", { 0 });
	chunk("IDAT", Bytes(20, 1));
	chunk("IEND", {});
	return out;
}

Bytes Jpeg()
{
	return { 0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 0xFF, 0xFE, 0, 6, 't', 'e', 's', 't',
		0xFF, 0xC0, 0, 17, 8, 0, 8, 0, 16, 3, 1, 0x11, 0, 2, 0x11, 1, 3, 0x11, 1, 0xFF, 0xDA, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0, 0xFF, 0xD9 };
}

Bytes Tga()
{
	Bytes out{ 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 4, 0, 32, 8 };
	out.resize(18 + 64, 9);
	return out;
}

Bytes Bmp()
{
	Bytes out{ 'B', 'M' };
	for (const std::uint32_t value : { 54u + 48u, 0u, 54u, 40u, 4u, 4u, 1u | 24u << 16, 0u, 48u, 0u, 0u, 0u, 0u }) Put(out, value);
	out.resize(54 + 48, 9);
	return out;
}

Bytes Exr()
{
	Bytes out{ 0x76, 0x2F, 0x31, 0x01, 2, 0, 0, 0 };
	const auto text = [&](const char* value) { out.insert(out.end(), value, value + std::strlen(value) + 1); };
	text("compression"), text("compression"), Put(out, 1u), out.push_back(0);
	text("channels"), text("chlist"), Put(out, 3u * 18u + 1u);
	for (const char* name : { "B", "G", "R" }) text(name), Put(out, 1u), Put(out, 0u), Put(out, 1u), Put(out, 1u);
	out.push_back(0);
	out.push_back(0);
	return out;
}

Bytes Hdr()
{
	Bytes out;
	PutText(out, "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\nEXPOSURE=1.0\n\n-Y 4 +X 4\n");
	out.resize(out.size() + 64, 128);
	return out;
}

// ---- KTX2 and DDS files, as their specifications lay them out ----

struct TestImage {
	Bytes file;
	std::vector<std::pair<std::size_t, std::size_t>> levels; // each mip's place and size
};

// 16x16 RGBA8 (VkFormat 37) with 5 mips, the smallest stored first as the specification recommends.
TestImage Ktx2(Random& random)
{
	TestImage texture;
	Bytes& out = texture.file;
	out = { 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, 13, 10, 0x1A, 10 };
	for (const std::uint32_t value : { 37u, 1u, 16u, 16u, 0u, 0u, 1u, 5u, 0u }) Put(out, value);
	for (const std::uint32_t value : { 200u, 44u, 0u, 0u }) Put(out, value); // the data format descriptor follows the level index; no key values
	Put(out, std::uint64_t(0));
	Put(out, std::uint64_t(0));
	const std::size_t index = out.size();
	out.resize(index + 5 * 24 + 44);
	Patch(out, 200, 44u);
	out[200 + 14] = 1; // KHR_DF_TRANSFER_LINEAR
	texture.levels.resize(5);
	for (int level = 4; level >= 0; --level) {
		const std::size_t side = 16u >> level, bytes = side * side * 4;
		texture.levels[level] = { out.size(), bytes };
		Patch(out, index + level * 24, static_cast<std::uint64_t>(out.size()));
		Patch(out, index + level * 24 + 8, static_cast<std::uint64_t>(bytes));
		Patch(out, index + level * 24 + 16, static_cast<std::uint64_t>(bytes));
		const Bytes data = random.Data(bytes);
		out.insert(out.end(), data.begin(), data.end());
	}
	return texture;
}

// 16x16 BC1 with 5 mips; with the DX10 header, which has an array size.
TestImage Dds(Random& random, bool dx10)
{
	TestImage texture;
	Bytes& out = texture.file;
	PutText(out, "DDS ");
	for (const std::uint32_t value : { 124u, 0x1u | 0x2u | 0x4u | 0x1000u | 0x20000u | 0x80000u, 16u, 16u, 128u, 0u, 5u }) Put(out, value);
	for (int i = 0; i < 11; ++i) Put(out, 0u);
	Put(out, 32u), Put(out, 4u), PutText(out, dx10 ? "DX10" : "DXT1");
	for (int i = 0; i < 5; ++i) Put(out, 0u);
	for (const std::uint32_t value : { 0x401008u, 0u, 0u, 0u, 0u }) Put(out, value);
	if (dx10) for (const std::uint32_t value : { 71u, 3u, 0u, 1u, 0u }) Put(out, value);
	for (std::size_t bytes : { 128, 32, 8, 8, 8 }) {
		texture.levels.push_back({ out.size(), bytes });
		const Bytes data = random.Data(bytes);
		out.insert(out.end(), data.begin(), data.end());
	}
	return texture;
}

using MakeProvider = std::shared_ptr<br::textures::ITextureMipProvider> (*)(std::shared_ptr<br::textures::ITextureByteSource>, std::string);

// What a provider gives for these bytes, if it accepts them.
std::string ReadMips(MakeProvider make, const Bytes& bytes, const TestImage* intact)
{
	const auto provider = make(br::textures::MakeMemoryTextureByteSource(std::make_shared<const Bytes>(bytes)), "pfiles");
	const auto shape = provider->DescribeTexture();
	if (!shape) return intact ? "no shape" : "";
	const auto& dimensions = shape->desc.imageDimensions;
	for (const std::uint32_t top : { 0u, 2u }) {
		std::shared_ptr<TextureSourceData> data;
		try {
			data = provider->ReadTextureMips(top);
		} catch (const std::exception& error) {
			if (intact) return std::string("the exception ") + error.what();
			continue;
		}
		if (!data) {
			if (intact) return "no data";
			continue;
		}
		if (data->subresources.size() != data->desc.imageDimensions.size()) return Format("%zu subresources for %zu dimensions", data->subresources.size(), data->desc.imageDimensions.size());
		for (std::size_t i = 0; i < data->subresources.size(); ++i) {
			const auto& got = data->subresources[i];
			if (!got) {
				if (top == 0) return Format("no subresource %zu of a whole read", i);
				continue;
			}
			if (got->size() != data->desc.imageDimensions[i].slicePitch) return Format("subresource %zu of %zu bytes, its shape says %zu", i, got->size(),
				static_cast<std::size_t>(data->desc.imageDimensions[i].slicePitch));
			// Every level's bytes come from the file: they are somewhere in it. A level of 4 bytes could match by chance, a longer one not.
			if (i < 3 && dimensions.size() == 5 && got->size() >= 16 && std::search(bytes.begin(), bytes.end(), got->begin(), got->end()) == bytes.end())
				return Format("subresource %zu with bytes that are not in the file", i);
			if (intact && (i >= intact->levels.size() || !std::equal(got->begin(), got->end(), bytes.begin() + intact->levels[i].first)))
				return Format("other bytes for level %zu", i);
		}
	}
	return {};
}

// ---- The processed textures' header index: one static object per process, so one process per case ----

namespace cache = br::processed_texture_cache;
constexpr int kIntact = 40, kThrew = 41, kInvalid = 42, kUnreadable = 43, kHuge = 44;

std::vector<std::wstring> CachedTextures()
{
	std::vector<std::wstring> paths;
	for (const wchar_t* name : { L"a.dstexcache", L"bb.dstexcache", L"ccc.dstexcache" }) paths.push_back(GetCacheFilePath(name, L"textures"));
	return paths;
}

// Reads the textures' headers through the index that is there; `save` writes the index as a run's end does.
int ReadHeadersOnce(bool save)
{
	NoDialogs();
	g_refuseAbove = std::size_t(512) << 20;
	int result = kIntact;
	const auto paths = CachedTextures();
	for (const auto& path : paths) {
		cache::FileHeader header{};
		try {
			if (!cache::ReadHeader(path, header)) result = kUnreadable;
			else {
				std::error_code ec;
				const std::uint64_t size = fs::file_size(path, ec);
				if (header.magic != cache::kMagic || header.version != cache::kVersion || header.headerSize != sizeof(header) || header.dataOffset < sizeof(header) ||
					header.dataSizeBytes == 0 || header.dataOffset > size || header.dataSizeBytes > size - header.dataOffset)
					result = kInvalid;
			}
		} catch (const std::exception&) {
			result = kThrew;
		}
		if (result != kIntact) break;
	}
	if (result == kIntact && g_largestRequest > (std::size_t(64) << 20)) result = kHuge;
	if (save) cache::SaveHeaderIndex();
	std::fflush(nullptr);
	TerminateProcess(GetCurrentProcess(), static_cast<UINT>(result));
	return result;
}

DWORD RunHeaderReader(bool save)
{
	std::vector<wchar_t> self(32768);
	GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size()));
	std::wstring command = L"\"" + std::wstring(self.data()) + (save ? L"\" --save-headers" : L"\" --read-headers");
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	if (!CreateProcessW(self.data(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return 1;
	DWORD code = 1;
	if (WaitForSingleObject(process.hProcess, 5000) == WAIT_TIMEOUT) TerminateProcess(process.hProcess, 0xE0000003u), WaitForSingleObject(process.hProcess, 1000);
	GetExitCodeProcess(process.hProcess, &code);
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return code;
}

std::string HeaderReaderSaid(DWORD code)
{
	switch (code) {
	case kIntact: return {};
	case kThrew: return "an exception from ReadHeader for an intact texture file";
	case kInvalid: return "a header that ReadHeader refuses when it reads the file itself";
	case kUnreadable: return "no header for an intact texture file";
	case kHuge: return "a request for more than 64 MiB";
	default: return Format("the reader's exit code 0x%08lx", code);
	}
}

void PrepareHeaderIndex(Context& context)
{
	_putenv_s("SARP_CACHE_ROOT", (context.root / "cache").string().c_str()); // before anything resolves it; the readers inherit it
	for (const auto& path : CachedTextures()) {
		cache::FileHeader header{};
		header.baseWidth = header.baseHeight = 4;
		header.mipLevels = header.arraySize = header.totalArraySlices = header.subresourceCount = 1;
		header.dataSizeBytes = 64;
		Bytes bytes;
		Put(bytes, header);
		bytes.resize(bytes.size() + 64, 3);
		WriteFile(path, bytes);
	}
	const fs::path index = GetCacheFilePath(L"processed_header_index.bin", L"textures");
	std::error_code ec;
	if (!context.Control(fs::equivalent(index.parent_path(), context.root / "cache" / "textures", ec), "the cache root is this test's folder")) return;
	if (!context.Control(RunHeaderReader(true) == kIntact && fs::exists(index), "a run reads three texture headers and writes their index")) return;
	if (!context.Control(RunHeaderReader(false) == kIntact, "the next run reads them through the index")) return;
	const Bytes valid = ReadFile(index);
	const auto add = [&](const std::string& what, const Bytes& bytes) {
		context.Add("header index, " + what, 1 << 20, [index, bytes] {
			WriteFile(index, bytes);
			return HeaderReaderSaid(RunHeaderReader(false));
		});
	};
	// The first entry: the path's length, the path, the header.
	const std::size_t header = 4 + Peek<std::uint32_t>(valid, 0) * sizeof(wchar_t);
	const auto patched = [&](std::size_t at, auto value) { Bytes bytes = valid; Patch(bytes, at, value); return bytes; };
	add("the first path's length 0xFFFFFFFF", patched(0, 0xFFFFFFFFu));
	add("the first path's length 0x10000000", patched(0, 0x10000000u));
	add("a data offset inside the header", patched(header + offsetof(cache::FileHeader, dataOffset), std::uint64_t(4)));
	add("a data size of 0", patched(header + offsetof(cache::FileHeader, dataSizeBytes), std::uint64_t(0)));
	add("a data offset near 2^64", patched(header + offsetof(cache::FileHeader, dataOffset), ~std::uint64_t(0) - 32));
	add("no bytes", {});
	for (std::uint32_t i = 0; i < context.count / 12; ++i) {
		const auto plan = PlanDamage(valid.size(), 0, 1, context.random);
		const Damage damage = plan[context.random.Below(plan.size())];
		add(damage.Text(), damage.Apply(valid));
	}
}

// ---- The pipeline cache file ----

void PreparePipelineCache(Context& context)
{
	using rhi::PipelineCacheLoadResult;
	rhi::detail::PipelineCacheIdentity identity;
	identity.backend = 1, identity.vendorId = 0x10DE, identity.deviceId = 0x2B85, identity.driverVersion = 0x123456789ull;
	const std::string path = (context.root / "pipelines" / "cache.bin").string();
	const auto trip = [identity, path](std::uint64_t seed) -> std::string {
		Random random(seed);
		const Bytes payload = random.Data(random.Chance(10) ? 0 : random.Below(5000));
		if (rhi::detail::WritePipelineCacheFile(path.c_str(), identity, payload.data(), payload.size()) != rhi::Result::Ok) return "a failed write";
		Bytes got(3);
		std::uint64_t hash = 0;
		const auto result = rhi::detail::ReadPipelineCacheFile(path.c_str(), identity, got, &hash);
		if (result != PipelineCacheLoadResult::Loaded) return rhi::detail::PipelineCacheLoadName(result);
		if (got != payload || hash != rhi::detail::PipelineCachePayloadHash(payload.data(), payload.size())) return "another payload";
		auto other = identity;
		(random.Chance(50) ? other.deviceId : other.vendorId) ^= 1;
		return rhi::detail::ReadPipelineCacheFile(path.c_str(), other, got) == PipelineCacheLoadResult::Stale && got.empty() ? "" : "another device's file accepted";
	};
	const std::string control = trip(context.seed);
	if (!context.Control(control.empty(), "a pipeline cache file reads back " + control)) return;
	for (std::uint32_t i = 0; i < context.count / 3; ++i) {
		const std::uint64_t seed = context.random.Next();
		context.Add(Format("pipeline cache of seed %llu", static_cast<unsigned long long>(seed)), 1 << 13, [trip, seed] { return trip(seed); });
	}
	const Bytes payload = context.random.Data(200);
	(void)rhi::detail::WritePipelineCacheFile(path.c_str(), identity, payload.data(), payload.size());
	constexpr std::size_t kReserved = offsetof(rhi::detail::PipelineCacheFileHeader, identity) + offsetof(rhi::detail::PipelineCacheIdentity, reserved);
	const Bytes valid = ReadFile(path);
	context.AddDamaged("pipeline cache", valid, sizeof(rhi::detail::PipelineCacheFileHeader), [identity, path, payload, valid](const Bytes& bytes, const Damage& damage) -> std::string {
		WriteFile(path, bytes);
		Bytes got;
		const auto result = rhi::detail::ReadPipelineCacheFile(path.c_str(), identity, got);
		if (result != PipelineCacheLoadResult::Loaded) return got.empty() ? "" : "a payload beside a refusal";
		const bool unused = damage.at >= kReserved && damage.at < kReserved + 4 && damage.type != Damage::Type::Truncate && damage.type != Damage::Type::Extend;
		const bool same = bytes.size() == sizeof(rhi::detail::PipelineCacheFileHeader) + payload.size() && got == payload;
		return same && (unused || bytes == valid) ? "" : "a damaged file loaded";
	});
}
}

int main(int argc, char** argv)
{
	if (argc == 2 && std::string_view(argv[1]) == "--read-headers") return ReadHeadersOnce(false);
	if (argc == 2 && std::string_view(argv[1]) == "--save-headers") return ReadHeadersOnce(true);
	return Main("pfiles_textures", {
		{ "image-header", [](Context& context) {
			const std::pair<const char*, Bytes> images[] = { { ".png", Png() }, { ".jpg", Jpeg() }, { ".tga", Tga() }, { ".bmp", Bmp() }, { ".exr", Exr() },
				{ ".hdr", Hdr() }, { ".ktx2", Ktx2(context.random).file }, { ".dds", Dds(context.random, false).file }, { ".dds", Dds(context.random, true).file } };
			const auto png = br::import::ReadImageHeader(images[0].second, ".png");
			if (!context.Control(png && png->channels == 3 && png->bitsPerChannel == 8, "a PNG's header says 3 channels of 8 bits")) return;
			for (const auto& [extension, bytes] : images) {
				if (!context.Control(br::import::ReadImageHeader(bytes, extension).has_value(), std::string("this test's ") + extension + " has a readable header")) return;
				context.AddDamaged(std::string("image") + extension, bytes, 200, [extension](const Bytes& damaged, const Damage&) -> std::string {
					const GuardedBytes guarded(damaged);
					for (const char* named : { extension, "", ".tga" }) (void)br::import::ReadImageHeader(std::span(guarded.data(), guarded.size()), named);
					return {};
				});
			}
		} },
		{ "ktx2", [](Context& context) {
			const TestImage texture = Ktx2(context.random);
			const std::string control = ReadMips(br::textures::MakeKtx2TextureMipProvider, texture.file, &texture);
			if (!context.Control(control.empty(), "an intact KTX2 reads back " + control)) return;
			// Level 0 where offset + length wraps to a place inside the file: 256 bytes are needed, more are stated.
			for (const std::uint64_t before : { std::uint64_t(4096), std::uint64_t(1) << 40 }) {
				Bytes bytes = texture.file;
				Patch(bytes, 80, std::uint64_t(0) - before);
				Patch(bytes, 88, before + 300);
				context.Add(Format("KTX2 level 0 stored %llu bytes before the file", static_cast<unsigned long long>(before)), bytes.size(),
					[bytes] { return ReadMips(br::textures::MakeKtx2TextureMipProvider, bytes, nullptr); });
			}
			context.AddDamaged("KTX2", texture.file, 200, [](const Bytes& bytes, const Damage&) { return ReadMips(br::textures::MakeKtx2TextureMipProvider, bytes, nullptr); });
		} },
		{ "dds", [](Context& context) {
			for (const bool dx10 : { false, true }) {
				const TestImage texture = Dds(context.random, dx10);
				const std::string control = ReadMips(br::textures::MakeDdsTextureMipProvider, texture.file, &texture);
				if (!context.Control(control.empty(), std::string(dx10 ? "an intact DX10 DDS reads back " : "an intact DDS reads back ") + control)) return;
				context.AddDamaged(dx10 ? "DDS with a DX10 header" : "DDS", texture.file, 148,
					[](const Bytes& bytes, const Damage&) { return ReadMips(br::textures::MakeDdsTextureMipProvider, bytes, nullptr); });
			}
		} },
		{ "pipeline-cache", PreparePipelineCache },
		{ "texture-header-index", PrepareHeaderIndex },
	});
}
