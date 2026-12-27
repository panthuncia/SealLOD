// The shaders' split of a thin film with no base (a THIN_MEDIUM closure alone): with SLAB_SURFACE_STRAIGHT_THROUGH_APART its lobe holds the
// scattered light alone, and MaterialsTreeSheetsThrough returns what goes straight through.
//
// Expected values: SlabCore's kind model, which SlabThinMediumTests checks for energy (SetSlabStraightThroughApart, StraightThrough). A clear
// coat over the film takes its own reflection, Schlick's at index 1.5. A film in a Layer's top passes nothing here: its cover does.
// Control: the body's reflection toward a light in front, which the split leaves alone.
//
// GPU (WARP), one dispatch, a group per case. Exit codes: 0 pass, 1 bug, 2 broken control or setup.

#include "SlabGpuHarness.h"

#include <ORGMaterials/MaterialKinds.h>
#include <ORGMaterials/Slab/SlabKinds.h>
#include <ORGMaterials/Slab/SlabTables.h>
#include <ORGMaterials/Slab/SlabThinMedium.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

namespace {

	using namespace org::materials::slab;
	using slab_gpu_test::Bytes;

	constexpr size_t kPoolWords = 1024, kCaseWords = 16;
	constexpr double kTolerance = 4.0e-3, kCoatTolerance = 0.03;

	struct Case {
		uint32_t record[8];
		float f0, roughness, muV, muL;
	};
	static_assert(sizeof(Case) == 48);

	double Error(const float* got, Vec3 expected) {
		return (std::max)({ std::abs(got[0] - expected.x), std::abs(got[1] - expected.y), std::abs(got[2] - expected.z) });
	}

	int Run(const std::filesystem::path& generated) {
		if (!org::materials::CloseKindsAndWriteDispatch(generated / "MaterialsKinds", [] { org::materials::RegisterThinMediumKind(); }).written) {
			std::printf("CONTROL broken: cannot write the registered kinds' dispatch\n");
			return 2;
		}
		std::vector<Case> cases;
		std::vector<SlabParameters> films;
		// Coloured, clear, absorbing without scattering, and thick.
		const std::vector<std::vector<double>> records = { { 0.95, 0.7, 0.3, 0.4, 1.0, 1.0, 1.0 }, { 0.8, 0.8, 0.8, 0.0, 1.0, 1.0, 1.0 },
			{ 0.0, 0.0, 0.0, 0.5, 1.0, 0.5, 0.25 }, { 0.98, 0.98, 0.98, 8.0, 1.0, 1.0, 1.0 } };
		for (const std::vector<double>& record : records) {
			for (double roughness : { 0.1, 0.6 }) {
				for (double mu : { 0.3, 0.9 }) {
					SlabParameters p;
					p.kind = ThinMediumKind().Id();
					p.f0 = Splat(0.04);
					p.f90 = Splat(1.0);
					p.roughness = roughness;
					p.kindRecord = ThinMediumKind().EncodeRecord(record);
					Case c{};
					std::copy(p.kindRecord.begin(), p.kindRecord.end(), c.record);
					c.f0 = 0.04f;
					c.roughness = static_cast<float>(roughness);
					c.muV = static_cast<float>(mu);
					c.muL = 0.7f;
					cases.push_back(c);
					films.push_back(p);
				}
			}
		}

		const std::vector<std::wstring> includes = { generated.wstring(), GPU_TEST_INCLUDE_DIR };
		const std::vector<uint8_t> shader = slab_gpu_test::CompileComputeShader(FILM_SPLIT_SHADER, includes,
			{ L"CASE_COUNT=" + std::to_wstring(cases.size()) + L"u", L"FILM_KIND=" + std::to_wstring(kThinMediumClosureKindId) + L"u" });
		const SlabTables& tables = BakedSlabTables();
		const std::vector<uint8_t> out = slab_gpu_test::RunOnGpu(shader, { Bytes(cases), Bytes(tables.ggx), Bytes(tables.fon), Bytes(tables.fuzz) },
			(kCaseWords * cases.size() + kPoolWords) * sizeof(uint32_t), static_cast<uint32_t>(cases.size()));
		std::vector<float> results(kCaseWords * cases.size());
		std::memcpy(results.data(), out.data(), results.size() * sizeof(float));

		SetSlabStraightThroughApart(true);
		int bugs = 0;
		for (size_t i = 0; i < cases.size(); ++i) {
			const float* r = results.data() + kCaseWords * i;
			const SurfaceClosure c = MakeKindClosure(films[i], { 0.0, 0.0, 1.0 }, 1.0, kSurfaceNoCover, -1.0);
			const double muV = cases[i].muV, muL = cases[i].muL;
			const Vec3 v{ std::sqrt(1.0 - muV * muV), 0.0, muV }, l{ 0.0, std::sqrt(1.0 - muL * muL), muL };
			const Vec3 body = KindOf(c).EvaluateLocal(tables, c, l, v).diffuse * muL;
			if (!(Error(r + 8, body) <= kTolerance)) {
				std::printf("CONTROL broken: case %zu: the body reflects %.4f %.4f %.4f, expected %.4f %.4f %.4f\n", i, r[8], r[9], r[10], body.x, body.y, body.z);
				return 2;
			}
			const Vec3 straight = KindOf(c).StraightThrough(tables, c, muV);
			const Vec3 lobe = KindOf(c).EvaluateLocal(tables, c, { l.x, l.y, -muL }, v).transmission * muL;
			const Vec3 coated = straight * (1.0 - 0.04 - 0.96 * std::pow(1.0 - muV, 5.0));
			const auto check = [&](const char* what, const float* got, Vec3 expected, double tolerance) {
				if (Error(got, expected) <= tolerance) return;
				std::printf("BUG film, case %zu: %s: expected %.4f %.4f %.4f, got %.4f %.4f %.4f\n", i, what, expected.x, expected.y, expected.z, got[0], got[1], got[2]);
				++bugs;
			};
			check("straight through", r, straight, kTolerance);
			check("the scattered light's lobe", r + 4, lobe, kTolerance);
			check("straight through under a clear coat", r + 12, coated, kCoatTolerance);
			if (r[15] != 0.0f) {
				std::printf("BUG film, case %zu: a film in a Layer's top passes %.4f straight through beside its cover\n", i, r[15]);
				++bugs;
			}
		}
		std::printf("CONTROL ok\n");
		if (bugs != 0) return 1;
		std::printf("PASS\n");
		return 0;
	}
}

int main() {
	const std::filesystem::path generated = std::filesystem::temp_directory_path() / ("Regression_film_split-" + std::to_string(GetCurrentProcessId()));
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
