// Damaged files of the processed texture cache. The renderer reads them straight into video memory, so the preprocessor's check
// (ConditionTextureOnCpu, CheckTextureCache) is what finds a changed byte: it builds the texture again. An intact file is left as it
// is, and is read once however many runs ask. CPU only.
//
//   program                 the test
//   program --check         one run of CheckTextureCache in the cache the environment names; its exit code says what it did

#include "rev_test_support.h"

#include <BasicRenderer/Assets/CachePaths.h>
#include <BasicRenderer/Assets/Texture.h>
#include <BasicRenderer/Assets/TexturePipeline.h>

#include "Assets/Textures/Cache/ProcessedTextureCache.h"
#include "Assets/Textures/Processing/TextureProcessingManager.h"

#include <Windows.h>

#include <cstring>
#include <memory>

namespace {
namespace fs = std::filesystem;
namespace cache = br::processed_texture_cache;
using br::textures::TextureConditionResult;
using Bytes = std::vector<char>;

constexpr std::size_t kSize = 64;

std::shared_ptr<TextureAsset> Texture(const std::string& name, unsigned seed)
{
	std::vector<std::uint8_t> bytes(18u, std::uint8_t(0)); // an uncompressed .tga
	bytes[2] = 2;
	bytes[12] = bytes[14] = static_cast<std::uint8_t>(kSize);
	bytes[16] = 24;
	bytes[17] = 0x20;
	for (std::size_t i = 0; i < kSize * kSize * 3u; ++i) bytes.push_back(static_cast<std::uint8_t>(i / 7u * seed));
	br::textures::TextureRequest request;
	request.source.identity = name;
	request.source.version = "1";
	request.source.formatHint = ".tga";
	request.source.data = br::textures::MemoryTextureSource{ .bytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes)) };
	request.preferSRGB = true;
	request.processing = MakeMaterialTextureProcessingSettings(TextureSemantic::BaseColor, true, name);
	return br::textures::RequestTexture(std::move(request));
}

fs::path FileOf(const std::shared_ptr<TextureAsset>& texture)
{
	return TextureProcessingManager::ConditionedCachePath(texture->PipelineCacheKey());
}

Bytes Read(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return Bytes(std::istreambuf_iterator<char>(in), {});
}

void Write(const fs::path& path, const Bytes& bytes)
{
	std::ofstream(path, std::ios::binary | std::ios::trunc).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

// One changed bit in the payload. The size stays; the write time does too when `quiet`, as with a failing disk.
void Damage(const fs::path& path, bool quiet)
{
	const auto time = fs::last_write_time(path);
	Bytes bytes = Read(path);
	bytes[sizeof(cache::FileHeader) + 100u] ^= 0x10;
	Write(path, bytes);
	if (quiet) fs::last_write_time(path, time);
}

constexpr int kChecked = 100; // + 10 * files read + damaged files

int CheckInAnotherProcess(bool full)
{
	std::vector<wchar_t> self(32768);
	GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size()));
	std::wstring command = L"\"" + std::wstring(self.data()) + L"\" --check";
	SetEnvironmentVariableW(L"BR_TEXTURE_CACHE_FULL_CHECK", full ? L"1" : nullptr);
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	if (!CreateProcessW(self.data(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return -1;
	DWORD code = 1;
	if (WaitForSingleObject(process.hProcess, 20000) == WAIT_TIMEOUT) TerminateProcess(process.hProcess, 1), WaitForSingleObject(process.hProcess, 1000);
	GetExitCodeProcess(process.hProcess, &code);
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return static_cast<int>(code);
}

int g_result = rev::kPass;

void Expect(bool holds, const char* what)
{
	std::printf(holds ? "ok: %s\n" : "BUG D283: expected %s\n", what);
	if (!holds) g_result = rev::kBug;
}

bool SamePixels(const TextureSourceData& a, const TextureSourceData& b)
{
	if (a.subresources.size() != b.subresources.size()) return false;
	for (std::size_t i = 0; i < a.subresources.size(); ++i) {
		if (*a.subresources[i] != *b.subresources[i]) return false;
	}
	return true;
}

int Run(const fs::path& root)
{
	const auto first = Texture("d283-first", 3u), second = Texture("d283-second", 5u);
	const fs::path firstFile = FileOf(first), secondFile = FileOf(second);
	std::error_code ec;
	if (!rev::Control(fs::equivalent(fs::path(GetCacheFilePath(L"x", L"textures")).parent_path(), root / "cache" / "textures", ec),
			"the cache is this test's own")) return rev::kBroken;
	if (!rev::Control(br::textures::ConditionTextureOnCpu(first) == TextureConditionResult::Built &&
			br::textures::ConditionTextureOnCpu(second) == TextureConditionResult::Built && fs::exists(firstFile) && fs::exists(secondFile),
			"two textures are built")) return rev::kBroken;
	const Bytes firstBytes = Read(firstFile), secondBytes = Read(secondFile);
	const auto pixels = br::textures::LoadPreparedTextureOnCpu(first);
	if (!rev::Control(pixels && !pixels->subresources.empty(), "a built texture is read back")) return rev::kBroken;

	// Intact.
	const auto condition = [](const auto& texture) { return br::textures::ConditionTextureOnCpu(texture); };
	Expect(condition(first) == TextureConditionResult::AlreadyCached && condition(second) == TextureConditionResult::AlreadyCached,
		"intact files not to be built again");
	Expect(cache::VerifiedFileReads() == 2u, "each file read once");
	Expect(condition(first) == TextureConditionResult::AlreadyCached && cache::VerifiedFileReads() == 2u, "an intact file not read twice");

	// Damaged.
	Damage(firstFile, false);
	Expect(condition(first) == TextureConditionResult::Built, "a changed byte to be found and the texture built again");
	Expect(Read(firstFile) == firstBytes, "the file built again to be the one before the damage");
	Expect(Read(secondFile) == secondBytes, "the other file left alone");
	Bytes header = firstBytes;
	header[offsetof(cache::FileHeader, channels)] ^= 1;
	Write(firstFile, header);
	Expect(condition(first) == TextureConditionResult::Built && Read(firstFile) == firstBytes, "a changed header byte to be found");
	Damage(firstFile, false);
	const auto repaired = br::textures::LoadPreparedTextureOnCpu(first);
	Expect(repaired && SamePixels(*repaired, *pixels) && Read(firstFile) == firstBytes, "a reader on the CPU to find the damage and repair it");

	// A file from before there were checksums gets one, and is not built again.
	Write(secondFile, Bytes(secondBytes.begin(), secondBytes.end() - sizeof(cache::FileTrailer)));
	Expect(condition(second) == TextureConditionResult::AlreadyCached && Read(secondFile) == secondBytes, "a file without a checksum to be given one");

	// Later runs.
	Expect(condition(first) == TextureConditionResult::AlreadyCached, "the repaired file to be intact");
	cache::SaveVerifiedFiles();
	Expect(CheckInAnotherProcess(false) == kChecked, "the next run to read no file");
	Expect(CheckInAnotherProcess(true) == kChecked + 20, "a full check to read both files");
	Damage(firstFile, true);
	Expect(CheckInAnotherProcess(true) == kChecked + 21 && !fs::exists(firstFile), "a full check to find damage that kept the write time");
	Damage(secondFile, false);
	Expect(CheckInAnotherProcess(false) == kChecked + 11 && !fs::exists(secondFile), "an ordinary check to find a file that changed");
	return g_result;
}
}

int main(int argc, char** argv)
{
	if (argc > 1 && std::strcmp(argv[1], "--check") == 0) {
		const auto check = br::textures::CheckTextureCache();
		std::fflush(nullptr);
		return kChecked + static_cast<int>(10u * check.read + check.damaged);
	}
	SetEnvironmentVariableW(L"BR_TEXTURE_CACHE_FULL_CHECK", nullptr);
	return rev::Main("d283_texture_cache_check", Run);
}
