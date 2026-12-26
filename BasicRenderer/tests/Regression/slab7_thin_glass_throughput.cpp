// slab-F2 (round 7): clear thin-walled glass captures as opaque. AVBOIT's occupancy and capture phases take the throughput Q from the
// program's throughput-only kernel, whose U knows media alone; the shade phase adds the thin specular transmission. The volume then holds
// an opaque sheet at the pane's depth, and every blended fragment behind it is hidden.
//
// Expected value: clear thin glass of index 1.5 (F0 0.04) seen along its normal passes 1 - 0.04 of the light behind it (Schlick at normal
// incidence, the one interface the material model has), in both phases. The capture phase must give the same Q as the shade phase
// (host/clod/clod_material_resolve.hlsli: "what ClodHostSurfaceThrough answers for the surface ClodHostEvaluateSurface makes").
// Controls: the shade phase's Q of the glass, and both phases' Q of an ordinary blended surface of opacity 0.25 (0.75).
//
// GPU (WARP), two dispatches of one thread. Exit codes: 0 pass, 1 bug, 2 broken control or setup.

#include "SlabGpuHarness.h"

#include <ORGMaterials/Graph/MaterialCompiler.h>
#include <ORGMaterials/Graph/MaterialHlsl.h>
#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <ORGMaterials/Graph/MaterialProgram.h>
#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/MaterialInstanceData.h>
#include <ORGMaterials/MaterialKinds.h>
#include <ORGMaterials/Slab/SlabTables.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace org::materials;
using namespace org::materials::graph;
using org::materials::graph::library::OpenPBRSurfaceArguments;
using slab_gpu_test::Bytes;

namespace {

	using Row = std::array<float, 4>;
	constexpr uint32_t kInputSlots = 64;

	const ProviderRegistry& Providers() {
		static const ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			return r;
		}();
		return registry;
	}

	std::wstring Wide(const std::string& s) { return { s.begin(), s.end() }; }

	// The shade phase's Q and coverage, then the capture phase's.
	std::array<float, 8> Evaluate(const OpenPBRSurfaceArguments& arguments, const std::filesystem::path& generated) {
		CompileOptions options;
		options.tables = &slab::BakedSlabTables();
		const CompileResult compiled = CompileMaterial(BuildOpenPBRSurface(arguments), Providers(), options);
		if (!compiled.Ok()) throw std::runtime_error("the material does not compile:\n" + FormatDiagnostics(compiled.diagnostics));
		const GeneratedProgram program = GenerateProgramHlsl(*compiled.program, Providers());
		if (!program.ok) throw std::runtime_error("no HLSL:\n" + FormatDiagnostics(program.diagnostics));
		const std::filesystem::path file = generated / program.includePath;
		std::filesystem::create_directories(file.parent_path());
		std::ofstream(file, std::ios::binary) << program.source;

		MaterialInstancePool pool;
		pool.Add(0, *compiled.program, compiled.instance, program, [](uint32_t, const RoleBinding&) { return ProgramTextureBinding{}; });
		std::vector<uint8_t> constants = pool.Constants();
		if (constants.empty()) constants.resize(16, 0);
		std::vector<MaterialBindingSpanEntry> spans = pool.Spans();
		if (spans.empty()) spans.push_back({});

		// Every host input is present and reads (0, 0, 1): the normal is +Z, whatever slot it has. Matrices are the identity.
		std::vector<Row> inputs(size_t(kInputSlots) * 4, Row{});
		for (uint32_t slot = 0; slot < kInputSlots; ++slot) {
			inputs[slot * 4] = { 0.0f, 0.0f, 1.0f, 0.0f };
			inputs[slot * 4 + 3] = { 1.0f, 0.0f, 0.0f, 0.0f };
		}
		std::vector<Row> matrices(size_t(kInputSlots) * 4, Row{});
		for (size_t r = 0; r < matrices.size(); ++r) matrices[r][r % 4] = 1.0f;
		const std::vector<Row> fields(size_t(kInputSlots) * 9, Row{});
		const std::vector<Row> dynamic(16, Row{});
		const std::vector<std::array<uint32_t, 4>> params = { { 1u, kInputSlots, 0u, 0u }, { 0u, 0u, 0u, 0u } };

		const std::vector<std::wstring> includes = { generated.wstring(), GPU_TEST_INCLUDE_DIR, MATERIALS_CODEGEN_DATA_DIR,
			std::filesystem::path(SLAB_THIN_GLASS_SHADER).parent_path().wstring() };
		const std::vector<std::wstring> defines = { L"MATERIAL_PROGRAM_FILE=\"" + Wide(program.includePath) + L"\"", L"MATERIAL_PROGRAM=" + Wide(program.ns),
			L"MATERIALS_KERNEL_FIT=1" };
		const std::vector<uint8_t> shader = slab_gpu_test::CompileComputeShader(SLAB_THIN_GLASS_SHADER, includes, defines, nullptr, L"cs_6_2");
		const slab::SlabTables& tables = slab::BakedSlabTables();
		const std::vector<uint8_t> out = slab_gpu_test::RunOnGpu(shader,
			{ constants, Bytes(spans), Bytes(pool.Rows()), Bytes(inputs), Bytes(matrices), Bytes(fields), Bytes(dynamic), Bytes(params), Bytes(tables.fuzz),
				Bytes(tables.ggx), Bytes(tables.fon), Bytes(tables.average) },
			256, 1);
		std::array<float, 8> result{};
		std::memcpy(result.data(), out.data(), sizeof(result));
		return result;
	}

	bool Near(const float* q, float expected) {
		for (int c = 0; c < 3; ++c) {
			if (!(std::abs(q[c] - expected) <= 0.03f)) return false;
		}
		return true;
	}

	int Run(const std::filesystem::path& generated) {
		// SPECULAR_TRANSMISSION is a registered kind: registered before the providers list the nodes, its dispatch ahead of the stub.
		if (!CloseKindsAndWriteDispatch(generated / "MaterialsKinds", {}).written) {
			std::printf("CONTROL broken: cannot write the registered kinds' dispatch\n");
			return 2;
		}

		OpenPBRSurfaceArguments sheet;
		sheet.alphaMode = AlphaMode::Blend;
		sheet.opacity = 0.25;
		const std::array<float, 8> blended = Evaluate(sheet, generated);

		OpenPBRSurfaceArguments glass;
		glass.transmission = true;
		glass.transmissionWeight = 1.0;
		glass.thinWalled = true;
		glass.roughness = 0.1;
		const std::array<float, 8> pane = Evaluate(glass, generated);

		if (!Near(blended.data(), 0.75f) || !Near(blended.data() + 4, 0.75f) || !Near(pane.data(), 0.96f)) {
			std::printf("CONTROL broken: opacity 0.25 passes %.4f (shade) and %.4f (capture), expected 0.75; glass passes %.4f (shade), expected 0.96\n",
				blended[0], blended[4], pane[0]);
			return 2;
		}
		std::printf("CONTROL ok\n");
		if (!Near(pane.data() + 4, 0.96f)) {
			std::printf("BUG slab-F2: expected clear thin glass to pass (0.96 0.96 0.96) in the capture phase, as in the shade phase (%.4f %.4f %.4f), "
						"got (%.4f %.4f %.4f)\n",
				pane[0], pane[1], pane[2], pane[4], pane[5], pane[6]);
			return 1;
		}
		std::printf("PASS\n");
		return 0;
	}
}

int main() {
	const std::filesystem::path generated =
		std::filesystem::temp_directory_path() / ("Regression_slab7_thin_glass_throughput-" + std::to_string(GetCurrentProcessId()));
	int result = 2;
	try {
		result = Run(generated);
	} catch (const std::exception& e) {
		std::printf("CONTROL broken: %s\n", e.what());
	}
	std::error_code ec;
	std::filesystem::remove_all(generated, ec);
	return result;
}
