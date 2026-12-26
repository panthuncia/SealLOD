// bruse-F3 (CPU: DXC, no device). The compile manifest's replay (PSOManager::PrecompileRecordedShaderBundles) ends by writing the
// manifest. Its comment gives the expected value: "Keeps what compiled, and whatever the runtime recorded meanwhile." A bundle
// recorded while the replay runs (another part of the preprocess compiling a shader) must still be in the file afterwards.
#include "Pipeline/PipelineState/PSOManager.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include <BasicRenderer/Assets/CachePaths.h>
#include <BasicRenderer/Assets/ShaderArtifactCompilation.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>

#include "bruse6_test_support.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

std::string Manifest() {
	std::ifstream in(br::shaderstore::ManifestPath(), std::ios::binary);
	return { std::istreambuf_iterator<char>(in), {} };
}

void Compile(const std::filesystem::path& shader, const wchar_t* value) {
	ShaderInfoBundle bundle({ DxcDefine{ L"BRUSE_VALUE", value } });
	bundle.computeShader = ShaderInfo(shader.wstring(), L"MainCS", L"cs_6_6");
	br::assets::PrecompileShaderBundleArtifact(bundle);
}

int Check(const std::filesystem::path& shader) {
	br::assets::InitializeShaderArtifactCompiler();
	Compile(shader, L"11111");
	if (!bruse::Control(Manifest().find("11111") != std::string::npos, "a compiled bundle is recorded in the manifest")) return bruse::kBroken;

	bool recordedMeanwhile = false;
	const auto replay = PSOManager::GetInstance().PrecompileRecordedShaderBundles([&](std::size_t, std::size_t) {
		if (recordedMeanwhile) return;
		Compile(shader, L"22222");
		recordedMeanwhile = Manifest().find("22222") != std::string::npos;
	});
	const std::string after = Manifest();
	if (!bruse::Control(replay.resolved == 1 && replay.failed == 0, "the replay compiled the recorded bundle")) return bruse::kBroken;
	if (!bruse::Control(recordedMeanwhile, "the second bundle was in the manifest while the replay ran")) return bruse::kBroken;
	if (!bruse::Control(after.find("11111") != std::string::npos, "the replayed bundle is still in the manifest")) return bruse::kBroken;
	if (after.find("22222") == std::string::npos) {
		std::printf("BUG F3: expected the bundle recorded during the replay to stay in the manifest, got a manifest without it\n");
		return bruse::kBug;
	}
	return bruse::kPass;
}

int Test() {
	const auto base = std::filesystem::temp_directory_path() / "Regression_bruse6_manifest_replay";
	std::error_code ec;
	std::filesystem::remove_all(base, ec);
	std::filesystem::create_directories(base);
	SetCacheRootPath(base / "cache");
	const auto shader = base / "manifest.hlsl";
	std::ofstream(shader, std::ios::binary) << "RWByteAddressBuffer result : register(u0);\n"
		"[numthreads(1, 1, 1)] void MainCS() { result.Store(0, BRUSE_VALUE); }\n";
	br::TaskSchedulerManager::GetInstance().InitializeForPlugin(2);
	const int result = Check(shader);
	br::TaskSchedulerManager::GetInstance().Cleanup();
	// The store stays open until the process ends, so its folder may not go completely.
	std::filesystem::remove_all(base, ec);
	return result;
}

} // namespace

int main() { return bruse::Run(&Test); }
