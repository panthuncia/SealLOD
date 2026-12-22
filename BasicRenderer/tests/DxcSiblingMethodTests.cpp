// DxcSiblingMethodTests (W170, Materials_Cutover.md): whether the vendored DXC still crashes compiling a kind whose method calls a
// sibling method of its interface struct (implicitly on `this`). The kinds' HLSL works around it by calling free functions
// (slabExtensionF82.hlsli's SlabF82Factor, slabClosureThinMedium.hlsli's SlabThinMediumTransmission). This test compiles the
// generic kind test's shader (slab_kind_generic_test.hlsl, as SlabKindGenericGpuTests does, at -O3 cs_6_0) with the thin medium
// cover's MeanRoundTrip calling its own Transmission, in a child process, since the crash takes the process down.
//
// Passes while DXC crashes there (the workaround stays). Fails once it compiles: the workaround can go, with W170 and this test.

#include <Windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <ExampleMaterialKinds/ExampleKinds.h>
#include "TestKinds.h"
#include <ORGMaterials/Slab/SlabKinds.h>
#include <ORGMaterials/Slab/SlabThinMedium.h>
#include "SlabGpuHarness.h"

using namespace org::materials::slab;
using namespace slab_gpu_test;

namespace {

	std::string ReadFile(const std::filesystem::path& path) {
		std::ifstream in(path, std::ios::binary);
		Require(bool(in), "cannot read " + path.string());
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	void WriteFile(const std::filesystem::path& path, const std::string& text) {
		std::filesystem::create_directories(path.parent_path());
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		out << text;
		Require(bool(out), "cannot write " + path.string());
	}

	// The child: the generic kind test's kinds and shader, with the thin medium cover's MeanRoundTrip calling Transmission.
	int Compile(const std::filesystem::path& generated) {
		example_kinds::RegisterExampleKinds({});
		test_kinds::RegisterTestKinds();
		RegisterExtensionKind(ThinFilmExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(AnisotropyExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(F82Extension(), kind_modules::kMaterials);
		RegisterExtensionKind(InteriorExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(DiffuseTransmissionExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(SubsurfaceExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(SpecularTransmissionExtension(), kind_modules::kMaterials);
		RegisterClosureKind(ThinMediumKind(), kind_modules::kMaterials);
		CloseKindRegistration();
		WriteFile(generated / "MaterialsKinds" / "slabRegisteredKinds.hlsli", GenerateRegisteredKindsHlsl());
		for (const char* name : { "externalDiffuse.hlsli", "externalTwoTone.hlsli", "exampleBrush.hlsli" }) {
			WriteFile(generated / "ExampleKindsShaders" / name, ReadFile(std::filesystem::path(EXAMPLE_KINDS_SHADER_DIR) / name));
		}
		for (const char* name : { "testRipple.hlsli", "testVeil.hlsli" }) {
			WriteFile(generated / "TestKinds" / name, ReadFile(std::filesystem::path(TEST_KINDS_SHADER_DIR) / name));
		}
		// The cover's file, found ahead of the staged one (the generated folder is first on the include path).
		const std::filesystem::path relative = std::filesystem::path("MaterialsShaders") / "include" / "slabClosureThinMedium.hlsli";
		std::string cover = ReadFile(std::filesystem::path(SLAB_GPU_TEST_INCLUDE_DIR) / relative);
		const std::string from = "return crossing * crossing;";
		const size_t at = cover.find(from);
		Require(at != std::string::npos, "MeanRoundTrip's return not found in slabClosureThinMedium.hlsli");
		cover.replace(at, from.size(), "return crossing * crossing * Transmission(c, 0.5f);");
		WriteFile(generated / relative, cover);
		_putenv_s("BR_GPU_TESTS_DXIL_CACHE", "off");
		const std::vector<std::wstring> includes = { generated.wstring(), SLAB_GPU_TEST_INCLUDE_DIR };
		CompileComputeShader(SLAB_KIND_GENERIC_TEST_SHADER, includes, {});
		return 0;
	}

} // namespace

int main(int argc, char** argv) {
	try {
		if (argc == 3 && std::string(argv[1]) == "--compile") return Compile(argv[2]);
		const std::filesystem::path generated = std::filesystem::temp_directory_path() / ("DxcSiblingMethodTests-" + std::to_string(GetCurrentProcessId()));
		wchar_t self[MAX_PATH];
		GetModuleFileNameW(nullptr, self, MAX_PATH);
		std::wstring command = L"\"" + std::wstring(self) + L"\" --compile \"" + generated.wstring() + L"\"";
		STARTUPINFOW startup{ sizeof(startup) };
		PROCESS_INFORMATION process{};
		Require(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != 0, "cannot start the child");
		WaitForSingleObject(process.hProcess, INFINITE);
		DWORD code = 0;
		GetExitCodeProcess(process.hProcess, &code);
		CloseHandle(process.hThread);
		CloseHandle(process.hProcess);
		std::error_code ec;
		std::filesystem::remove_all(generated, ec);
		if (code == 0u) {
			std::printf("FAIL: DXC now compiles a kind method calling a sibling method: W170's workaround can go (remove W170 and this test)\n");
			return 1;
		}
		if (code == 1u) {
			std::printf("FAIL: the child failed without crashing (see its output above)\n");
			return 1;
		}
		std::printf("PASS: DXC still crashes on a kind method calling a sibling method (exit 0x%08lx): W170's workaround stays\n", code);
		return 0;
	} catch (const std::exception& error) {
		std::printf("FAIL: %s\n", error.what());
		return 1;
	}
}
