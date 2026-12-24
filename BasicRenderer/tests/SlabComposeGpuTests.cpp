// SlabComposeGpuTests (docs/material/Slab_Implementation_Plan.md P2.3): slabCompose.hlsli on WARP against SlabCore's f64
// composition reference (SlabCompose.h). The fixture is the plan's varnished metal: a tinted varnish over a mix of brushed
// gold and red plastic by a scratch mask, evaluated at several mask values under a light sweep independent of the view.
// Two more surfaces cover the rest of the composer: two nested covers over a partially covered emissive base, and a
// coverage-weighted emissive slab.
//
// Unlike SlabGpuTests, the GPU reads its directional albedos from slabTables.hlsli's bilinear tables
// (org::materials::slab::BakedSlabTables), while the reference uses the quadratures directly: the tolerance covers table resolution, and
// the measured worst error is printed.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <string>
#include <vector>

#include <ORGMaterials/Slab/SlabCompiler.h>
#include <ORGMaterials/Slab/SlabCompose.h>
#include <ORGMaterials/Slab/SlabGraph.h>
#include <ORGMaterials/Slab/SlabReference.h>
#include <ORGMaterials/Slab/SlabTables.h>
#include <ORGMaterials/Slab/SlabValidate.h>
#include "SlabGpuHarness.h"

using namespace org::materials::slab;
using namespace slab_gpu_test;

namespace {

	// The case layout (CASE_NODES, CASE_SLABS in the shader) and the general composer's maximums.
	constexpr uint32_t kMaxNodes = 10;
	constexpr uint32_t kMaxSlabs = 4;
	constexpr uint32_t kGeneralMaxNodes = 8;

	// Mirrors ComposeCase in tests/data/slab_compose_test.hlsl.
	struct ComposeCase {
		float l[4];
		float v[4];
		uint32_t header[4];
		uint32_t nodeIndices[kMaxNodes][4];
		float nodeValues[kMaxNodes][4];
		float slabData[kMaxSlabs * 5][4];
	};
	static_assert(sizeof(ComposeCase) == 16 * (3 + 2 * kMaxNodes + 5 * kMaxSlabs));

	struct Expected {
		Vec3 bsdf;
		Vec3 emission;
		double coverage = 0.0;
		std::string label;
	};

	const TexelSampler kNoTextures = [](const SlabGraph&, const ValueNode&) { return std::array<double, 4>{}; };

	struct Builder {
		SlabGraphBuilder b;
		NodeId Slab(Vec3 albedo, Vec3 f0, double roughness, double sigma = 0.0, Vec3 emission = {}) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(albedo.x, albedo.y, albedo.z);
			d.f0 = b.Constant(f0.x, f0.y, f0.z);
			d.roughness = b.Constant(roughness);
			d.diffuseRoughness = b.Constant(sigma);
			d.emission = b.Constant(emission.x, emission.y, emission.z);
			return b.Slab(d);
		}
		NodeId Coat(double f0, double roughness, Vec3 tint, double distance) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0, f0, f0);
			d.roughness = b.Constant(roughness);
			d.mediumTransmittance = b.Constant(tint.x, tint.y, tint.z);
			d.mediumDistance = b.Constant(distance);
			return b.Slab(d, "coat");
		}
		SlabGraph Finish(NodeId root) {
			b.SetRoot(root);
			SlabGraph g = b.Build();
			const auto diagnostics = Validate(g);
			Require(!HasErrors(diagnostics), "invalid test graph:\n" + FormatDiagnostics(g, diagnostics));
			return g;
		}
	};

	// The plan's fixture: a varnish over Mix(brushed gold, red plastic, scratch).
	SlabGraph VarnishedMetal(double scratch) {
		Builder t;
		const NodeId varnish = t.Coat(0.04, 0.08, { 0.9, 0.8, 0.6 }, 1.0e-3);
		const NodeId gold = t.Slab(Splat(0.0), { 1.0, 0.78, 0.34 }, 0.3);
		const NodeId plastic = t.Slab({ 0.7, 0.08, 0.05 }, Splat(0.04), 0.55, 0.3);
		return t.Finish(t.b.Layer(varnish, t.b.Mix(gold, plastic, t.b.Constant(scratch)), t.b.Constant(0.2e-3)));
	}

	// Two nested covers over a partially covered emissive base.
	SlabGraph NestedCovers() {
		Builder t;
		const NodeId clear = t.Coat(0.04, 0.2, Splat(1.0), 1.0e-3);
		const NodeId tinted = t.Coat(0.06, 0.4, { 0.5, 0.7, 0.9 }, 1.0e-3);
		const NodeId base = t.Slab({ 0.6, 0.6, 0.6 }, Splat(0.04), 0.7, 1.0, { 0.4, 0.2, 0.1 });
		const NodeId inner = t.b.Layer(tinted, t.b.Weight(base, t.b.Constant(0.7)), t.b.Constant(0.5e-3));
		return t.Finish(t.b.Layer(clear, inner, t.b.Constant(0.1e-3)));
	}

	SlabGraph WeightedEmissive() {
		Builder t;
		const NodeId slab = t.Slab({ 0.2, 0.5, 0.8 }, { 0.5, 0.5, 0.5 }, 0.06, 0.0, { 1.0, 2.0, 3.0 });
		return t.Finish(t.b.Weight(slab, t.b.Constant(0.6)));
	}

	void Flatten(const SlabGraph& g, ComposeCase& c) {
		Require(g.nodes.size() <= kMaxNodes && g.slabs.size() <= kMaxSlabs, "fixture exceeds the GPU maximums");
		c.header[0] = g.root;
		for (size_t i = 0; i < g.nodes.size(); ++i) {
			const SurfaceNode& n = g.nodes[i];
			c.nodeIndices[i][0] = static_cast<uint32_t>(n.kind);
			c.nodeIndices[i][1] = n.a == kInvalidId ? 0u : n.a;
			c.nodeIndices[i][2] = n.b == kInvalidId ? 0u : n.b;
			c.nodeIndices[i][3] = n.slab == kInvalidId ? 0u : n.slab;
			c.nodeValues[i][0] = n.weight == kInvalidId ? 1.0f : float(EvaluateValue(g, n.weight, kNoTextures)[0]);
			c.nodeValues[i][1] = n.thickness == kInvalidId ? 0.0f : float(EvaluateValue(g, n.thickness, kNoTextures)[0]);
		}
		for (uint32_t s = 0; s < g.slabs.size(); ++s) {
			const SlabParameters p = ResolveSlabParameters(g, s, kNoTextures);
			const auto put = [](float* out, Vec3 a, double w) {
				out[0] = float(a.x); out[1] = float(a.y); out[2] = float(a.z); out[3] = float(w);
			};
			put(c.slabData[s * 5 + 0], p.diffuseAlbedo, p.roughness);
			put(c.slabData[s * 5 + 1], p.f0, p.diffuseRoughness);
			put(c.slabData[s * 5 + 2], p.f90, p.hasMedium ? 1.0 : 0.0);
			put(c.slabData[s * 5 + 3], p.emission, p.mediumDistance);
			put(c.slabData[s * 5 + 4], p.mediumTransmittance, 0.0);
		}
	}

	void AddCases(const SlabGraph& g, const std::string& name, std::vector<ComposeCase>& cases, std::vector<Expected>& expected) {
		const ComposedSurface composed = ComposeSurface(g, kNoTextures);
		const SurfaceReference reference(composed);
		ComposeCase base{};
		Flatten(g, base);
		for (double thetaV : { 0.0, 30.0, 60.0, 80.0 }) {
			const Vec3 v = DirectionFromAngles(thetaV * kPi / 180.0, 0.0);
			for (double thetaL : { 0.0, 20.0, 40.0, 60.0, 80.0 }) {
				for (double phi : { 0.0, 90.0, 180.0, 270.0 }) {
					const Vec3 l = DirectionFromAngles(thetaL * kPi / 180.0, phi * kPi / 180.0);
					ComposeCase c = base;
					c.l[0] = float(l.x); c.l[1] = float(l.y); c.l[2] = float(l.z);
					c.v[0] = float(v.x); c.v[1] = float(v.y); c.v[2] = float(v.z);
					cases.push_back(c);
					char label[160];
					std::snprintf(label, sizeof(label), "%s thV %.0f thL %.0f phi %.0f", name.c_str(), thetaV, thetaL, phi);
					expected.push_back({ reference.Evaluate(l, v), reference.Emission(v), composed.root.coverage, label });
				}
			}
		}
	}

	// Error of a GPU triple against the reference, relative to the reference's largest channel plus an absolute floor.
	double ChannelError(const float* gpu, Vec3 ref, double absoluteFloor) {
		const double r[3] = { ref.x, ref.y, ref.z };
		const double scale = (std::max)({ std::abs(ref.x), std::abs(ref.y), std::abs(ref.z) }) + absoluteFloor;
		double worst = 0.0;
		for (int ch = 0; ch < 3; ++ch) {
			if (!std::isfinite(gpu[ch])) {
				return 1.0e30;
			}
			worst = (std::max)(worst, std::abs(gpu[ch] - r[ch]) / scale);
		}
		return worst;
	}

	// One shader variant and the cases it runs.
	struct Batch {
		std::string name;
		std::vector<std::wstring> defines;
		std::vector<ComposeCase> cases;
		std::vector<Expected> expected;
		uint32_t instructions = 0;
		std::vector<float> values;
	};

	// A coat with partial coverage over a mix of partially covered slabs: every optional Weight of LayerMix2.
	SlabGraph WeightedCoatOverMix() {
		Builder t;
		const NodeId coat = t.Coat(0.05, 0.15, { 0.7, 0.9, 0.8 }, 1.0e-3);
		const NodeId gold = t.Slab(Splat(0.0), { 1.0, 0.78, 0.34 }, 0.25);
		const NodeId plastic = t.Slab({ 0.2, 0.5, 0.7 }, Splat(0.04), 0.6, 0.5, { 0.2, 0.1, 0.0 });
		const NodeId mix = t.b.Mix(t.b.Weight(gold, t.b.Constant(0.9)), t.b.Weight(plastic, t.b.Constant(0.7)), t.b.Constant(0.4));
		return t.Finish(t.b.Layer(t.b.Weight(coat, t.b.Constant(0.6)), mix, t.b.Constant(0.5e-3)));
	}

	// A partially covered metal mixed with an emissive plastic: Mix2 with a weighted input.
	SlabGraph WeightedMix() {
		Builder t;
		const NodeId metal = t.Slab(Splat(0.0), { 0.95, 0.64, 0.54 }, 0.15);
		const NodeId plastic = t.Slab({ 0.2, 0.4, 0.7 }, Splat(0.04), 0.8, 0.3, { 0.3, 0.6, 0.9 });
		return t.Finish(t.b.Mix(t.b.Weight(metal, t.b.Constant(0.8)), plastic, t.b.Constant(0.5)));
	}

} // namespace

int main() {
	try {
		using Clock = std::chrono::steady_clock;
		Clock::time_point stageStart = Clock::now();
		const auto stage = [&](const char* name) {
			const Clock::time_point now = Clock::now();
			std::printf("  %s: %.2f s\n", name, std::chrono::duration<double>(now - stageStart).count());
			std::fflush(stdout);
			stageStart = now;
		};
		std::vector<std::pair<std::string, SlabGraph>> fixtures;
		for (double scratch : { 0.0, 0.35, 1.0 }) {
			char name[48];
			std::snprintf(name, sizeof(name), "varnished metal scratch %.2f", scratch);
			fixtures.push_back({ name, VarnishedMetal(scratch) });
		}
		fixtures.push_back({ "nested covers", NestedCovers() });
		fixtures.push_back({ "weighted emissive", WeightedEmissive() });
		fixtures.push_back({ "weighted coat over mix", WeightedCoatOverMix() });
		fixtures.push_back({ "weighted mix", WeightedMix() });

		// The general composer on the authored fixtures and on every compiled tier (SlabCompiler.h) that fits its node maximum.
		// (The per-template batches went with slabTemplates.hlsli, Materials_Cutover.md stage 14a.)
		std::vector<Batch> batches(1);
		batches[0].name = "general";
		for (const auto& [name, graph] : fixtures) {
			if (graph.nodes.size() <= kGeneralMaxNodes) {
				AddCases(graph, name, batches[0].cases, batches[0].expected);
			}
			const CompileResult compiled = CompileSurface(graph);
			Require(compiled.valid, name + " did not compile:\n" + FormatDiagnostics(graph, compiled.diagnostics));
			for (const TierResult& tier : compiled.tiers) {
				if (tier.graph.nodes.size() > kGeneralMaxNodes) {
					continue;
				}
				AddCases(tier.graph, name + " tier " + std::to_string(tier.maxClosures), batches[0].cases, batches[0].expected);
			}
		}
		stage("reference");
		const SlabTables& tables = BakedSlabTables();
		stage("tables");

		// Every variant compiles and runs on its own WARP device, concurrently.
		std::vector<std::future<void>> runs;
		for (Batch& batch : batches) {
			runs.push_back(std::async(std::launch::async, [&tables, &batch] {
				const auto shader = CompileComputeShader(SLAB_COMPOSE_TEST_SHADER, SLAB_GPU_TEST_INCLUDE_DIR, batch.defines, &batch.instructions);
				if (batch.cases.empty()) {
					return;
				}
				const std::vector<uint8_t> bytes = RunOnGpu(shader, { Bytes(batch.cases), Bytes(tables.ggx), Bytes(tables.fon), Bytes(tables.average), Bytes(tables.fuzz) },
					batch.cases.size() * 2 * sizeof(float) * 4, static_cast<uint32_t>((batch.cases.size() + 63) / 64));
				batch.values.resize(batch.cases.size() * 8);
				std::memcpy(batch.values.data(), bytes.data(), bytes.size());
			}));
		}
		for (auto& run : runs) {
			run.get();
		}
		stage("compile + GPU");

		// Table resolution bounds the agreement (bilinear in roughness and mu; the reference reads dense quadratures). Set from
		// the measured worst error with 2x margin (2026-12-07: BSDF 7.5e-3, the varnish's near-mirror lobe at normal view;
		// emission 2.6e-4); a BSDF value near zero is judged against the floor. OP9.3b: BSDF 0.021, the varnished metal at
		// 80 degrees both ways (8e-4, under the floor), where the smooth varnish's and the gold's compensation lobes are ratios
		// of small complements of Ess that the tables resolve to a few percent (W111).
		constexpr double kBsdfTolerance = 4.0e-2;
		constexpr double kEmissionTolerance = 1.0e-3;
		constexpr double kBsdfFloor = 1.0e-3;
		size_t failures = 0;
		for (const Batch& batch : batches) {
			double worstBsdf = 0.0;
			double worstEmission = 0.0;
			double worstCoverage = 0.0;
			size_t worstIndex = 0;
			for (size_t i = 0; i < batch.cases.size(); ++i) {
				const float* bsdf = &batch.values[i * 8];
				const float* emission = &batch.values[i * 8 + 4];
				const Expected& e = batch.expected[i];
				const double bsdfError = ChannelError(bsdf, e.bsdf, kBsdfFloor);
				const double emissionError = ChannelError(emission, e.emission, 1.0e-6);
				const double coverageError = std::abs(double(batch.values[i * 8 + 7]) - e.coverage);
				if (bsdfError > worstBsdf) {
					worstBsdf = bsdfError;
					worstIndex = i;
				}
				worstEmission = (std::max)(worstEmission, emissionError);
				worstCoverage = (std::max)(worstCoverage, coverageError);
				if (bsdfError > kBsdfTolerance || emissionError > kEmissionTolerance || coverageError > 1.0e-6) {
					if (failures++ < 10) {
						const Vec3 r = e.bsdf;
						std::printf("FAIL [%s] %s: bsdf gpu (%.6g %.6g %.6g) ref (%.6g %.6g %.6g), emission error %.3g, coverage error %.3g\n",
							batch.name.c_str(), e.label.c_str(), bsdf[0], bsdf[1], bsdf[2], r.x, r.y, r.z, emissionError, coverageError);
					}
				}
			}
			std::printf("%-16s %5u DXIL instructions, %4zu cases: worst BSDF error %.3g%s%s, emission %.3g, coverage %.3g\n", batch.name.c_str(),
				batch.instructions, batch.cases.size(), worstBsdf, batch.cases.empty() ? "" : " at ",
				batch.cases.empty() ? "" : batch.expected[worstIndex].label.c_str(), worstEmission, worstCoverage);
		}
		Require(failures == 0, std::to_string(failures) + " cases outside tolerance");
		std::puts("SlabComposeGpuTests passed");
		return 0;
	}
	catch (const std::exception& e) {
		std::fprintf(stderr, "SlabComposeGpuTests failed: %s\n", e.what());
		return 1;
	}
}
