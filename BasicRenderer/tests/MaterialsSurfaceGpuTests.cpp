// OP4 stage 1 of the materials overhaul (Materials_Overhaul_Plan.md §11 OP4; docs/material/Materials_Surface_Gpu.md): the GPU
// surface files (surfaceRecord, surfaceFit, surfaceCompose, surfaceLighting .hlsli) on WARP against their SlabCore twins, on
// random forms and on every fixture material's surface:
//   record    CPU-encoded pixels decoded on the GPU (values, structure) and re-encoded (the same bits); GPU-encoded forms decoded
//             on the CPU (the same pixel as the CPU encoder's)
//   fit       GPU plans applied against SlabFit ApplyFitPlan, per preset and on random plans
//   compose   MixOver and LayerOver with a synthetic overlay source then the overlay plan, against ComposeOverlay, MixOver,
//             LayerOver; the endpoints exact, the plan continuous in the weight
//   lighting  the N4 state sum over decoded records against NormalFormModel (ChainStates) over many directions, Layer over Mix
//             included; N8 emission against NormalFormModel::Emission
//   sampling  the path tracer's sampling (surfaceSampling.hlsli, Materials_Cutover.md C7) over decoded records: the sampled
//             integral of f cos against quadrature (unbiased), at most 1 (white furnace), the pdf's integral, support, and
//             reciprocity of the lighting
//   cost      the DXIL instruction counts of the lighting classes (simple, small, general): printed
//
// --registered registers the example kind (EXTERNAL_DIFFUSE, a 16-byte record) and the test kinds (TestKinds.h: TEST_VEIL, a
// 32-byte record and its own cover role; TEST_RIPPLE, a two-unit extension), writes the generated dispatch
// (GenerateRegisteredKindsHlsl) and their HLSL ahead of the runtime directory, and runs the parts on random forms holding them:
// storage layout 9 with the extension table, two extensions on a closure and registered kinds in tops (record), the fit's
// extension merges (fit) and the cover roles in lighting (lighting). Without it every compile takes the checked-in stub.
//
//   MaterialsSurfaceGpuTests [--registered] --mtlx-libraries <dir> --orgmlib <dir> <fixture.mtlx>...

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <random>
#include <string>
#include <vector>

#include "SlabGpuHarness.h"
#include "TestKinds.h"

#include <ExampleMaterialKinds/ExampleKinds.h>

#include <ORGMaterials/MaterialsMtlx.h>
#include <ORGMaterials/OverlaySources.h>
#include <ORGMaterials/Graph/MaterialCompiler.h>
#include <ORGMaterials/Graph/MaterialHlsl.h>
#include <ORGMaterials/Graph/MaterialProgram.h>
#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Slab/ParallelFor.h>
#include <ORGMaterials/Slab/SlabFit.h>
#include <ORGMaterials/Slab/SlabKinds.h>
#include <ORGMaterials/Slab/SlabNormalForm.h>
#include <ORGMaterials/Slab/SlabRecord.h>
#include <ORGMaterials/Slab/SlabStorage.h>
#include <ORGMaterials/Slab/SlabTables.h>
#include <ORGMaterials/Slab/SlabThinMedium.h>

using namespace slab_gpu_test;
using namespace org::materials::slab;
using namespace org::materials::graph;
namespace mtlx = org::materials::mtlx;

namespace {

	struct Arguments {
		std::string mtlxLibraries;
		std::string orgmlib;
		std::vector<std::string> fixtures;
	} g_args;

	// --registered: the registered kinds' generated include folder, ahead of the runtime directory in every compile.
	bool g_registered = false;
	std::wstring g_kindsInclude;

	// The shader's form capacity (every mode but the cost one): MATERIALS_FORM_MAX_CLOSURES, MATERIALS_FORM_MAX_SINKS.
	constexpr uint32_t kMaxClosures = 8;
	constexpr uint32_t kMaxSinks = 4;
	constexpr uint32_t kMaxNodes = 2 * kMaxClosures - 1 + kMaxSinks;
	constexpr uint32_t kFormHead = 12, kFormNode = 7, kFormClosure = 56; // head: ..., emission (6-8), occupied (9-11)
	// A closure's words (materials_surface_test.hlsl FORM_CLOSURE): record 29-36, the extension list 37, the extension slots
	// (slot k's eight words at 38 + 8k) and their strengths (54 + k).
	constexpr uint32_t kFormRecord = 29, kFormExtensionList = 37, kFormExtensionWords = 38, kFormExtensionStrength = 54;
	constexpr uint32_t kFormWords = kFormHead + kFormNode * kMaxNodes + kFormClosure * kMaxClosures;
	constexpr uint32_t kStoredWords = 18; // header, 16 guide floats, record offset / record words
	constexpr uint32_t kRecordCap = 128; // materials_surface_test.hlsl RECORD_CAP
	constexpr uint32_t kOpsPerCase = 16;

	enum Mode : uint32_t { kDecode = 1, kEncode = 2, kFit = 3, kCompose = 4, kLight = 5, kEmission = 6, kCost = 7, kMerge = 8, kSample = 9, kPolicy = 10, kComposeClosure = 11 };

	std::vector<std::string> g_failures;
	void Fail(std::string message) {
		if (g_failures.size() < 40) {
			std::printf("  FAIL %s\n", message.c_str());
		}
		g_failures.push_back(std::move(message));
	}

	template <class T> std::vector<uint8_t> Bytes(const std::vector<T> &v) {
		std::vector<uint8_t> b(v.size() * sizeof(T));
		if (!b.empty()) {
			std::memcpy(b.data(), v.data(), b.size());
		}
		return b;
	}

	std::vector<uint8_t> Shader(Mode mode, std::vector<std::wstring> defines = {}, uint32_t *instructions = nullptr) {
		defines.push_back(L"MATERIALS_SURFACE_TEST=" + std::to_wstring(static_cast<uint32_t>(mode)));
		if (const char *extra = std::getenv("MATERIALS_SURFACE_DEFINE")) {
			defines.push_back(std::wstring(extra, extra + std::strlen(extra)));
		}
		if (mode != kCost) {
			if (std::ranges::none_of(defines, [](const std::wstring &d) { return d.starts_with(L"MATERIALS_FORM_MAX_CLOSURES="); })) {
				defines.push_back(L"MATERIALS_FORM_MAX_CLOSURES=" + std::to_wstring(kMaxClosures));
			}
			defines.push_back(L"MATERIALS_FORM_MAX_SINKS=" + std::to_wstring(kMaxSinks));
		}
		const auto start = std::chrono::steady_clock::now();
		std::vector<std::wstring> includes{SLAB_GPU_TEST_INCLUDE_DIR};
		if (!g_kindsInclude.empty()) {
			includes.insert(includes.begin(), g_kindsInclude);
		}
		std::vector<uint8_t> shader = CompileComputeShader(MATERIALS_SURFACE_TEST_SHADER, includes, defines, instructions, L"cs_6_0");
		if (std::getenv("MATERIALS_SURFACE_DEBUG")) {
			std::printf("  (DXC %.1f s for mode %u)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), static_cast<uint32_t>(mode));
		}
		return shader;
	}

	// Runs a mode: t0 cases, t1 aux, t2 second, t3 the counts (cases, words in second), t4-t7 the baked tables. Root SRVs carry
	// no size, so GetDimensions is undefined on them: the shader takes the counts from t3.
	std::vector<uint32_t> Run(const std::vector<uint8_t> &shader, const std::vector<uint32_t> &cases, const std::vector<uint32_t> &aux,
							  const std::vector<uint32_t> &second, size_t outputWords, uint32_t threads) {
		const auto start = std::chrono::steady_clock::now();
		const SlabTables &t = BakedSlabTables();
		const auto nonEmpty = [](const std::vector<uint32_t> &v) { return v.empty() ? std::vector<uint32_t>{0u} : v; };
		const std::vector<uint8_t> bytes = RunOnGpu(shader,
			{Bytes(nonEmpty(cases)), Bytes(nonEmpty(aux)), Bytes(nonEmpty(second)),
			 Bytes(std::vector<uint32_t>{threads, static_cast<uint32_t>(second.size())}), Bytes(t.ggx), Bytes(t.fon),
			 Bytes(t.average), Bytes(t.fuzz)},
			outputWords * 4, (threads + 63) / 64);
		std::vector<uint32_t> out(outputWords);
		std::memcpy(out.data(), bytes.data(), outputWords * 4);
		if (std::getenv("MATERIALS_SURFACE_DEBUG")) {
			std::printf("  (WARP %.1f s for %u threads)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), threads);
		}
		return out;
	}

	uint32_t F(double v) { return std::bit_cast<uint32_t>(static_cast<float>(v)); }
	double D(uint32_t w) { return static_cast<double>(std::bit_cast<float>(w)); }
	double Round(double v) { return static_cast<double>(static_cast<float>(v)); }
	Vec3 Round(Vec3 v) { return {Round(v.x), Round(v.y), Round(v.z)}; }

	// --- Forms as the shader's words ----------------------------------------------------------------------------------------

	RecordSurface Rounded(RecordSurface s) {
		for (NormalFormClosure &c : s.form.closures) {
			c.weight = Round(c.weight);
			c.crossing = Round(c.crossing);
			SlabParameters &p = c.parameters;
			p.diffuseAlbedo = Round(p.diffuseAlbedo);
			p.f0 = Round(p.f0);
			p.f90 = Round(p.f90);
			p.roughness = Round(p.roughness);
			p.diffuseRoughness = Round(p.diffuseRoughness);
			p.emission = Round(p.emission);
			p.mediumTransmittance = Round(p.mediumTransmittance);
			p.mediumDistance = Round(p.mediumDistance);
		}
		for (NormalFormSplit &s2 : s.form.splits) {
			s2.weight = Round(s2.weight);
		}
		for (RecordClosureExtras &e : s.extras) {
			e.normal = Round(e.normal);
			for (RecordExtension &x : e.extensions) {
				x.strength = Round(x.strength);
			}
		}
		s.emission = Round(s.emission);
		s.coverage = Round(s.coverage);
		s.form.occlusion = Round(s.form.occlusion);
		return s;
	}

	void PutForm(std::vector<uint32_t> &out, const RecordSurface &s) {
		const size_t at = out.size();
		out.resize(at + kFormWords, 0u);
		uint32_t *w = out.data() + at;
		const NormalForm &form = s.form;
		const uint32_t c = static_cast<uint32_t>(form.closures.size());
		const uint32_t nodes = c + static_cast<uint32_t>(form.splits.size());
		if (c > kMaxClosures) {
			throw std::runtime_error("PutForm: too many closures");
		}
		std::vector<int> parent(kMaxNodes, -1), child0(kMaxNodes, -1), child1(kMaxNodes, -1), kind(kMaxNodes, -1);
		std::vector<uint32_t> side(kMaxNodes, 0);
		std::vector<double> weight(kMaxNodes, 0.0);
		for (uint32_t sp = 0; sp < form.splits.size(); ++sp) {
			kind[c + sp] = static_cast<int>(form.splits[sp].kind);
			weight[c + sp] = form.splits[sp].weight;
		}
		for (uint32_t i = 0; i < c; ++i) {
			const NormalFormClosure &cl = form.closures[i];
			weight[i] = cl.weight;
			for (size_t k = 0; k < cl.path.size(); ++k) {
				const int node = static_cast<int>(c + cl.path[k].split);
				const int next = k + 1 < cl.path.size() ? static_cast<int>(c + cl.path[k + 1].split) : static_cast<int>(i);
				(cl.path[k].side == 0 ? child0 : child1)[node] = next;
				parent[next] = node;
				side[next] = cl.path[k].side;
			}
		}
		const int root = c == 0 ? -1 : (form.closures[0].path.empty() ? 0 : static_cast<int>(c + form.closures[0].path[0].split));
		w[0] = c;
		w[1] = nodes;
		w[2] = static_cast<uint32_t>(root);
		w[3] = s.overlay ? 1u : 0u;
		w[4] = F(s.coverage);
		w[5] = F(form.occlusion);
		w[6] = F(s.emission.x), w[7] = F(s.emission.y), w[8] = F(s.emission.z);
		for (uint32_t n = 0; n < kMaxNodes; ++n) {
			uint32_t *o = w + kFormHead + kFormNode * n;
			o[0] = static_cast<uint32_t>(parent[n]);
			o[1] = side[n];
			o[2] = static_cast<uint32_t>(child0[n]);
			o[3] = static_cast<uint32_t>(child1[n]);
			o[4] = F(weight[n]);
			o[5] = static_cast<uint32_t>(kind[n]);
			o[6] = n < nodes ? 1u : 0u;
		}
		for (uint32_t i = 0; i < kMaxClosures; ++i) {
			uint32_t *o = w + kFormHead + kFormNode * kMaxNodes + kFormClosure * i;
			SlabParameters p;
			double cw = 0.0, crossing = -1.0;
			Vec3 normal{0.0, 0.0, 1.0};
			RecordClosureExtras e;
			if (i < c) {
				p = form.closures[i].parameters;
				cw = form.closures[i].weight;
				crossing = form.closures[i].crossing;
				if (!s.extras.empty()) {
					e = s.extras[i];
					normal = e.normal;
				}
			}
			const auto put3 = [&](uint32_t k, Vec3 v) { o[k] = F(v.x), o[k + 1] = F(v.y), o[k + 2] = F(v.z); };
			o[0] = static_cast<uint32_t>(p.kind);
			o[1] = (p.hasMedium ? 1u : 0u) | (e.HasGlint() ? 2u : 0u);
			o[2] = F(cw);
			o[3] = F(crossing);
			put3(4, normal);
			put3(7, p.diffuseAlbedo);
			put3(10, p.f0);
			put3(13, p.f90);
			o[16] = F(p.roughness);
			o[17] = F(p.diffuseRoughness);
			put3(18, p.emission);
			put3(21, p.mediumTransmittance);
			o[24] = F(p.mediumDistance);
			for (uint32_t k = 0; k < 4; ++k) {
				o[25 + k] = 0u;
			}
			for (uint32_t k = 0; k < 8; ++k) {
				o[kFormRecord + k] = p.kindRecord[k];
			}
			// The extension list (count, then kind k at 2 + 5k) and the slots in storage order.
			uint32_t list = static_cast<uint32_t>(e.extensions.size());
			for (size_t k = 0; k < e.extensions.size() && k < 2; ++k) {
				const RecordExtension &x = e.extensions[k];
				list |= static_cast<uint32_t>(x.kind) << (2 + 5 * k);
				for (uint32_t j = 0; j < 8; ++j) {
					o[kFormExtensionWords + 8 * k + j] = x.words[j];
				}
				o[kFormExtensionStrength + k] = F(x.strength);
			}
			o[kFormExtensionList] = list;
		}
	}

	// The GPU's form, read back as SlabFit.cpp's ToForm reads its tree: alive closures in id order, splits by first use.
	RecordSurface GetForm(const uint32_t *w) {
		RecordSurface s;
		const uint32_t c = w[0];
		const int root = static_cast<int>(w[2]);
		s.overlay = w[3] != 0;
		s.coverage = D(w[4]);
		s.form.occlusion = D(w[5]);
		s.emission = {D(w[6]), D(w[7]), D(w[8])};
		const auto node = [&](uint32_t n) { return w + kFormHead + kFormNode * n; };
		std::vector<int> splitId(kMaxNodes, -1);
		for (uint32_t i = 0; i < c && root >= 0; ++i) {
			if (node(i)[6] == 0) {
				continue;
			}
			const uint32_t *o = w + kFormHead + kFormNode * kMaxNodes + kFormClosure * i;
			NormalFormClosure cl;
			SlabParameters &p = cl.parameters;
			p.kind = static_cast<ClosureKind>(o[0]);
			p.hasMedium = (o[1] & 1u) != 0;
			cl.weight = D(node(i)[4]);
			cl.crossing = D(o[3]);
			const auto get3 = [&](uint32_t k) { return Vec3{D(o[k]), D(o[k + 1]), D(o[k + 2])}; };
			p.diffuseAlbedo = get3(7);
			p.f0 = get3(10);
			p.f90 = get3(13);
			p.roughness = D(o[16]);
			p.diffuseRoughness = D(o[17]);
			p.emission = get3(18);
			p.mediumTransmittance = get3(21);
			p.mediumDistance = D(o[24]);
			for (uint32_t k = 0; k < 8; ++k) {
				p.kindRecord[k] = o[kFormRecord + k];
			}
			RecordClosureExtras e;
			e.normal = get3(4);
			const uint32_t list = o[kFormExtensionList];
			for (uint32_t k = 0; k < (list & 3u) && k < 2; ++k) {
				RecordExtension x;
				x.kind = static_cast<ExtensionKind>((list >> (2 + 5 * k)) & 31u);
				for (uint32_t j = 0; j < 8; ++j) {
					x.words[j] = o[kFormExtensionWords + 8 * k + j];
				}
				x.strength = D(o[kFormExtensionStrength + k]);
				e.extensions.push_back(x);
				cl.extensions.Add(x.kind);
			}
			std::vector<int> chain;
			for (int n = static_cast<int>(i); static_cast<int>(node(n)[0]) >= 0; n = static_cast<int>(node(n)[0])) {
				chain.push_back(n);
			}
			for (size_t k = chain.size(); k-- > 0;) {
				const int split = static_cast<int>(node(chain[k])[0]);
				if (splitId[split] < 0) {
					splitId[split] = static_cast<int>(s.form.splits.size());
					s.form.splits.push_back({static_cast<SplitKind>(node(split)[5]), D(node(split)[4])});
				}
				cl.path.push_back({static_cast<uint32_t>(splitId[split]), static_cast<uint8_t>(node(chain[k])[1])});
			}
			s.form.closures.push_back(cl);
			s.extras.push_back(e);
		}
		return s;
	}

	// --- Comparisons -------------------------------------------------------------------------------------------------------

	struct Worst {
		double value = 0.0;
		std::string where;
		void Add(double e, const std::string &w) {
			if (e > value) {
				value = e;
				where = w;
			}
		}
	};
	double Diff(Vec3 a, Vec3 b) { return (std::max)({std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z)}); }

	bool SameStructure(const NormalForm &a, const NormalForm &b) {
		if (a.closures.size() != b.closures.size() || a.splits.size() != b.splits.size()) {
			return false;
		}
		for (size_t s = 0; s < a.splits.size(); ++s) {
			if (a.splits[s].kind != b.splits[s].kind) {
				return false;
			}
		}
		for (size_t i = 0; i < a.closures.size(); ++i) {
			const auto &pa = a.closures[i].path, &pb = b.closures[i].path;
			if (pa.size() != pb.size() || a.closures[i].parameters.kind != b.closures[i].parameters.kind) {
				return false;
			}
			for (size_t k = 0; k < pa.size(); ++k) {
				if (pa[k].split != pb[k].split || pa[k].side != pb[k].side) {
					return false;
				}
			}
		}
		return true;
	}

	// Parameters and weights of two forms of one structure: the largest difference.
	double FormDifference(const NormalForm &a, const NormalForm &b, bool media = true) {
		double e = 0.0;
		for (size_t s = 0; s < a.splits.size(); ++s) {
			e = (std::max)(e, std::abs(a.splits[s].weight - b.splits[s].weight));
		}
		for (size_t i = 0; i < a.closures.size(); ++i) {
			const SlabParameters &p = a.closures[i].parameters, &q = b.closures[i].parameters;
			e = (std::max)({e, std::abs(a.closures[i].weight - b.closures[i].weight), Diff(p.diffuseAlbedo, q.diffuseAlbedo), Diff(p.f0, q.f0),
							Diff(p.f90, q.f90), std::abs(p.roughness - q.roughness), std::abs(p.diffuseRoughness - q.diffuseRoughness)});
			if (media && p.hasMedium && q.hasMedium) {
				e = (std::max)(e, Diff(LeafTransmittanceOf(BakedSlabTables(), a.closures[i]), LeafTransmittanceOf(BakedSlabTables(), b.closures[i])));
			}
			if (media && p.hasMedium != q.hasMedium) {
				e = (std::max)(e, 1.0);
			}
		}
		return e;
	}

	void Print(const char *what, const NormalForm &f) {
		std::printf("    %s: %zu closures, %zu splits\n", what, f.closures.size(), f.splits.size());
		for (const NormalFormSplit &s : f.splits) {
			std::printf("      split %s w=%.5f\n", s.kind == SplitKind::Mix ? "Mix" : "Layer", s.weight);
		}
		for (const NormalFormClosure &c : f.closures) {
			const SlabParameters &p = c.parameters;
			std::printf("      kind %u w=%.5f x=%.3f med=%d T=(%.4f %.4f %.4f)/%.3f rho=(%.4f %.4f %.4f) f0=(%.4f %.4f %.4f) f90=(%.4f %.4f %.4f) r=%.4f s=%.3f path", static_cast<uint32_t>(p.kind),
						c.weight, c.crossing, p.hasMedium ? 1 : 0, p.mediumTransmittance.x, p.mediumTransmittance.y, p.mediumTransmittance.z, p.mediumDistance,
						p.diffuseAlbedo.x, p.diffuseAlbedo.y, p.diffuseAlbedo.z, p.f0.x, p.f0.y, p.f0.z, p.f90.x, p.f90.y, p.f90.z, p.roughness, p.diffuseRoughness);
			for (const NormalFormStep &st : c.path) {
				std::printf(" %u.%u", st.split, st.side);
			}
			for (uint32_t k = 0; k < c.extensions.Size(); ++k) {
				std::printf("%s%u", k ? "," : " ext ", static_cast<uint32_t>(c.extensions[k]));
			}
			std::printf("\n");
		}
	}

	const std::array<std::array<Vec3, 2>, 24> &Directions() {
		static const std::array<std::array<Vec3, 2>, 24> dirs = [] {
			std::array<std::array<Vec3, 2>, 24> d{};
			std::mt19937 rng(7);
			std::uniform_real_distribution<double> u(0.0, 1.0);
			const auto hemi = [&](double minZ) {
				const double z = minZ + (1.0 - minZ) * u(rng), phi = 6.283185307179586 * u(rng), r = std::sqrt(1.0 - z * z);
				return Vec3{r * std::cos(phi), r * std::sin(phi), z};
			};
			d[0] = {Vec3{0.0, 0.0, 1.0}, Vec3{0.0, 0.0, 1.0}};
			for (size_t k = 1; k < d.size(); ++k) {
				d[k] = {Round(hemi(0.05)), Round(hemi(0.05))};
				d[k][0] = Round(Normalize(d[k][0]));
				d[k][1] = Round(Normalize(d[k][1]));
			}
			return d;
		}();
		return dirs;
	}

	// Two forms' responses over the directions: the largest difference relative to the response (+ a floor).
	// `count` limits the pairs (the first is normal incidence): NormalFormModel on 8-closure forms costs milliseconds per pair.
	double ResponseDifference(const NormalForm &a, const NormalForm &b, size_t count = 24) {
		const NormalFormModel ma(a), mb(b);
		double e = 0.0;
		for (size_t k = 0; k < count && k < Directions().size(); ++k) {
			const auto &d = Directions()[k];
			const Vec3 x = ma.Evaluate(d[0], d[1]) * d[0].z, y = mb.Evaluate(d[0], d[1]) * d[0].z;
			e = (std::max)(e, Diff(x, y) / ((std::max)({std::abs(y.x), std::abs(y.y), std::abs(y.z)}) + 0.02));
		}
		return e;
	}

	// The largest absolute difference of the cosine-weighted BSDFs over the test directions.
	double AbsoluteResponseDifference(const NormalForm &a, const NormalForm &b, size_t count = 24) {
		const NormalFormModel ma(a), mb(b);
		double e = 0.0;
		for (size_t k = 0; k < count && k < Directions().size(); ++k) {
			const auto &d = Directions()[k];
			e = (std::max)(e, Diff(ma.Evaluate(d[0], d[1]) * d[0].z, mb.Evaluate(d[0], d[1]) * d[0].z));
		}
		return e;
	}

	// --- Random forms ---------------------------------------------------------------------------------------------------

	struct Rng {
		std::mt19937 g;
		explicit Rng(uint32_t seed) : g(seed) {}
		double U(double lo = 0.0, double hi = 1.0) { return std::uniform_real_distribution<double>(lo, hi)(g); }
		uint32_t I(uint32_t n) { return std::uniform_int_distribution<uint32_t>(0, n - 1)(g); }
		Vec3 C(double lo = 0.0, double hi = 1.0) { return {U(lo, hi), U(lo, hi), U(lo, hi)}; }
	};

	struct RandomOptions {
		bool fuzz = true;
		bool media = true;
		bool glints = false;
		bool registered = false; // registered closure kinds and extensions (--registered)
		bool normals = false;  // distinct normals (else every closure on +z)
		bool emission = false;
		bool fullTops = false; // tops at full presence (product form)
	};

	SlabParameters RandomParameters(Rng &r, const RandomOptions &o, bool inTop) {
		SlabParameters p;
		const uint32_t pick = r.I(10);
		if (o.registered && pick >= 7) {
			// A registered kind of each record size (2, 4 and 8 words), its record from random parameters.
			const ClosureKindModel &kind = pick == 9 ? static_cast<const ClosureKindModel &>(test_kinds::kTestVeil)
										 : pick == 7 ? ThinMediumKind()
													 : KindOf(example_kinds::kExternalDiffuseId);
			p.kind = kind.Id();
			const std::vector<double> parameters{Round(r.U()), Round(r.U()), Round(r.U()), Round(r.U()), Round(r.U()), Round(r.U()), Round(r.U())};
			p.kindRecord = kind.EncodeRecord(std::span(parameters).first(kind.RecordInputs().empty() ? 0 : 1 + r.I(static_cast<uint32_t>(kind.RecordInputs().size()))));
		}
		if (o.fuzz && pick < 2) {
			p.kind = ClosureKind::Fuzz;
			p.diffuseAlbedo = r.C(0.1, 1.0);
			p.roughness = r.U(0.1, 1.0);
			p.f0 = Splat(0.0);
			p.f90 = Splat(0.0);
			p.emission = Splat(0.0);
			return p;
		}
		p.roughness = r.U(0.08, 1.0);
		p.diffuseRoughness = r.U(0.0, 1.0);
		p.f0 = r.I(3) == 0 ? r.C(0.3, 1.0) : Splat(r.U(0.02, 0.08));
		p.f90 = r.I(2) == 0 ? F90FromF0(p.f0) : r.C(0.5, 1.0);
		p.diffuseAlbedo = r.C(0.0, 0.95);
		if (o.media && (inTop ? r.I(3) != 0 : r.I(6) == 0)) {
			p.hasMedium = true;
			p.diffuseAlbedo = Splat(0.0);
			p.mediumTransmittance = r.C(0.2, 1.0);
			p.mediumDistance = r.U(0.5, 2.0);
		}
		if (o.emission && r.I(2) == 0) {
			p.emission = r.C(0.0, 2.0);
		}
		return p;
	}

	void EmitRandom(Rng &r, const RandomOptions &o, uint32_t count, double w, double crossing, std::vector<NormalFormStep> &path, RecordSurface &s) {
		if (count == 1) {
			NormalFormClosure c;
			c.parameters = RandomParameters(r, o, crossing >= 0.0);
			c.weight = w;
			c.crossing = crossing;
			c.path = path;
			s.form.closures.push_back(c);
			RecordClosureExtras e;
			if (o.normals) {
				const Vec3 n{r.U(-0.4, 0.4), r.U(-0.4, 0.4), 1.0};
				e.normal = r.I(2) == 0 ? Vec3{0.0, 0.0, 1.0} : Normalize(n);
			}
			size_t extensions = 0;
			for (const RecordClosureExtras &x : s.extras) {
				extensions += x.extensions.size();
			}
			if (o.glints && c.parameters.kind != ClosureKind::Fuzz && r.I(3) == 0 && extensions < kRecordMaxExtensions) {
				GlintContext g;
				g.cell = {r.I(30000), r.I(30000)};
				g.fraction = {r.U(0.0, 0.99), r.U(0.0, 0.99)};
				g.level = r.I(12);
				g.blend = r.U();
				g.sigma = {r.U(0.5, 2.0), r.U(-0.2, 0.2), r.U(0.5, 2.0)};
				g.microRoughness = r.U(0.01, 0.3);
				e.extensions.push_back(MakeGlintRecordExtension(g, r.U(0.2, 1.0)));
				++extensions;
			}
			if (o.glints && o.registered && c.parameters.kind != ClosureKind::Fuzz && r.I(2) == 0 && extensions < kRecordMaxExtensions) {
				// TEST_RIPPLE (two units), before or after a glint.
				RecordExtension x;
				x.kind = test_kinds::kTestRipple.Id();
				x.words = test_kinds::kTestRipple.Encode(std::vector<double>{Round(r.U()), Round(r.U(1.0, 16.0))});
				x.strength = r.U(0.2, 1.0);
				e.extensions.insert(r.I(2) == 0 ? e.extensions.begin() : e.extensions.end(), x);
				++extensions;
			}
			if (o.glints && o.registered && c.parameters.kind != ClosureKind::Fuzz && r.I(3) == 0 && extensions < kRecordMaxExtensions &&
				e.extensions.size() < kMaxExtensionsPerClosure) {
				// EXAMPLE_BRUSH (one unit), a third kind: two closures can then carry three between them, which a merge cannot
				// keep, so plans drop one first (SlabFit.h DropExtension).
				RecordExtension x;
				x.kind = example_kinds::kExampleBrushId;
				x.words = example_kinds::ExampleBrushExtension().Encode(std::vector<double>{Round(r.U(0.0, 0.9)), Round(r.U(-1.0, 1.0)), Round(r.U(-1.0, 1.0)), 0.5});
				x.strength = r.U(0.2, 1.0);
				e.extensions.insert(r.I(2) == 0 ? e.extensions.begin() : e.extensions.end(), x);
			}
			for (const RecordExtension &x : e.extensions) {
				s.form.closures.back().extensions.Add(x.kind);
			}
			s.extras.push_back(e);
			return;
		}
		const bool layer = r.I(2) == 0;
		const uint32_t a = 1 + r.I(count - 1);
		s.form.splits.push_back({layer ? SplitKind::Layer : SplitKind::Mix, w});
		const uint32_t sp = static_cast<uint32_t>(s.form.splits.size() - 1);
		if (layer) {
			const double c = o.fullTops || r.I(3) == 0 ? 1.0 : r.U(0.2, 1.0);
			const double thickness = r.U(0.0, 2.0);
			path.push_back({sp, 0});
			EmitRandom(r, o, a, w * c, thickness, path, s);
			path.back().side = 1;
			EmitRandom(r, o, count - a, w, crossing, path, s);
		} else {
			const double m = r.U(0.05, 0.95);
			const double keep = r.I(4) == 0 ? r.U(0.5, 1.0) : 1.0; // a Mix whose sides do not fill it
			path.push_back({sp, 0});
			EmitRandom(r, o, a, w * (1.0 - m) * keep, crossing, path, s);
			path.back().side = 1;
			EmitRandom(r, o, count - a, w * m * keep, crossing, path, s);
		}
		path.pop_back();
	}

	// Weights on a 2^-12 grid, splits recomputed bottom up (a Mix holds at least its sides, a Layer the larger): every sum the
	// fit takes is then exact in float and double alike, so the two take the same branches at presence 1.
	void DyadicWeights(NormalForm &form) {
		const auto q = [](double w) { return (std::max)(std::round(w * 4096.0), 1.0) / 4096.0; };
		const size_t c = form.closures.size();
		std::vector<std::array<double, 2>> sides(form.splits.size(), {0.0, 0.0});
		for (NormalFormClosure &cl : form.closures) {
			cl.weight = q(cl.weight);
		}
		for (size_t s = form.splits.size(); s-- > 0;) {
			sides[s] = {0.0, 0.0};
			for (size_t i = 0; i < c; ++i) {
				const auto &path = form.closures[i].path;
				for (size_t k = 0; k < path.size(); ++k) {
					if (path[k].split != s) {
						continue;
					}
					const double w = k + 1 < path.size() ? form.splits[path[k + 1].split].weight : form.closures[i].weight;
					sides[s][path[k].side] = w;
				}
			}
			const double sum = sides[s][0] + sides[s][1];
			form.splits[s].weight =
				form.splits[s].kind == SplitKind::Mix ? (std::max)(q(form.splits[s].weight), sum) : (std::max)(sides[s][0], sides[s][1]);
		}
	}

	RecordSurface RandomSurface(Rng &r, const RandomOptions &o, uint32_t count) {
		RecordSurface s;
		std::vector<NormalFormStep> path;
		EmitRandom(r, o, count, 1.0, -1.0, path, s);
		DyadicWeights(s.form);
		s.form.occlusion = r.U(0.5, 1.0);
		s.emission = r.C(0.0, 0.5);
		s.coverage = 1.0;
		return Rounded(s);
	}

	// Layer(clear coat, Mix(white diffuse, dark metal)): the case the mean-field rule gets wrong.
	RecordSurface CoatOverMix(double coatCoverage, double mix) {
		RecordSurface s;
		s.form.splits = {{SplitKind::Layer, 1.0}, {SplitKind::Mix, 1.0}};
		NormalFormClosure coat, white, metal;
		coat.parameters.hasMedium = true;
		coat.parameters.diffuseAlbedo = Splat(0.0);
		coat.parameters.f0 = Splat(0.04);
		coat.parameters.f90 = Splat(1.0);
		coat.parameters.roughness = 0.15;
		coat.parameters.mediumTransmittance = {0.9, 0.85, 0.7};
		coat.weight = coatCoverage;
		coat.crossing = 0.5;
		coat.path = {{0, 0}};
		white.parameters.diffuseAlbedo = Splat(0.95);
		white.parameters.f0 = Splat(0.04);
		white.parameters.f90 = Splat(1.0);
		white.parameters.roughness = 0.6;
		white.weight = 1.0 - mix;
		white.path = {{0, 1}, {1, 0}};
		metal.parameters.diffuseAlbedo = Splat(0.0);
		metal.parameters.f0 = {0.2, 0.2, 0.25};
		metal.parameters.f90 = Splat(1.0);
		metal.parameters.roughness = 0.3;
		metal.weight = mix;
		metal.path = {{0, 1}, {1, 1}};
		s.form.closures = {coat, white, metal};
		s.extras.assign(3, {});
		return Rounded(s);
	}

	// --- Fixtures ---------------------------------------------------------------------------------------------------------

	const ProviderRegistry &Providers() {
		static const ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			const auto add = [&](const char *name, BaseType type, ProviderDomain domain = ProviderDomain::Surface) {
				ProviderRegistration p;
				p.name = name;
				p.type = {type, Space::None};
				p.domain = domain;
				r.Register(std::move(p));
			};
			add("paint.color", BaseType::Color3);
			add("terrain.height", BaseType::Float, ProviderDomain::Field);
			add("terrain.layerWeights", BaseType::Vector4, ProviderDomain::Field);
			add("weather.wetness", BaseType::Float, ProviderDomain::Field);
			ProviderRegistration st;
			st.name = "st";
			st.type = {BaseType::Vector2, Space::None};
			st.requirements.bits = kRequireTexcoord;
			r.Register(std::move(st));
			return r;
		}();
		return registry;
	}

	struct Fixture {
		std::string name;
		std::shared_ptr<const Program> program;
		NormalForm form; // FitForm at the default inputs: fitShape's structure
		bool registered = false;
	};

	RecordSurface OverlaySource(bool fuzz);

	// The overlay sources the fixtures are compiled with (their programs then hold overlay plans for the kernel part).
	std::vector<OverlayShape> OverlayShapes() {
		return {{"wet", OverlayOperator::MixOver, OverlaySource(false).form}, {"moss", OverlayOperator::LayerOver, OverlaySource(true).form}};
	}

	std::vector<Fixture> LoadFixtures() {
		std::vector<Fixture> out;
		const std::shared_ptr<const mtlx::Libraries> libs = mtlx::Libraries::Load(g_args.mtlxLibraries, g_args.orgmlib);
		for (const std::string &path : g_args.fixtures) {
			mtlx::LoadOptions options;
			options.hostAttributes["texturesRoot"] = "C:/textures";
			const mtlx::LoadResult r = mtlx::LoadFile(*libs, path, options);
			for (const mtlx::LoadedMaterial &m : r.materials) {
				CompileOptions co;
				co.tables = &BakedSlabTables();
				co.overlays = OverlayShapes();
				const CompileResult c = CompileMaterial(m.graph, Providers(), co);
				if (!c.Ok() || !c.program->fitted) {
					continue;
				}
				const std::optional<NormalForm> form = FitForm(*c.program, c.instance, Providers(), &BakedSlabTables(), std::nullopt);
				// An empty surface (every closure at weight 0: fold.mtlx's parameter fold without a default, over an unregistered
				// list) has nothing to sample.
				if (!form || std::none_of(form->closures.begin(), form->closures.end(), [](const NormalFormClosure &cl) { return cl.weight > 0.0; })) {
					continue;
				}
				Fixture f;
				f.name = std::filesystem::path(path).filename().string() + " " + m.name;
				f.program = c.program;
				f.form = *form;
				for (const NormalFormClosure &cl : form->closures) {
					f.registered = f.registered || IsRegisteredKindId(static_cast<uint32_t>(cl.parameters.kind));
				}
				out.push_back(std::move(f));
			}
		}
		return out;
	}

	RecordSurface AsSurface(const NormalForm &form) {
		RecordSurface s;
		s.form = form;
		s.extras.assign(form.closures.size(), {});
		for (size_t i = 0; i < form.closures.size(); ++i) {
			if (form.closures[i].parameters.kind == ClosureKind::Fuzz) {
				continue;
			}
			// Each extension at its defaults (the fixtures' extensions are the default glint).
			for (const ExtensionKind kind : form.closures[i].extensions) {
				RecordExtension x;
				x.kind = kind;
				x.words = KindOf(kind).Encode({});
				s.extras[i].extensions.push_back(x);
			}
		}
		s.emission = Splat(0.0);
		return Rounded(s);
	}

	// --- Record tests ---------------------------------------------------------------------------------------------------

	void PutStored(std::vector<uint32_t> &cases, std::vector<uint32_t> &pool, const EncodedSurface &e, uint32_t index) {
		cases.push_back(e.header);
		const GuideTexels &g = e.guide;
		for (int k = 0; k < 4; ++k) cases.push_back(F(g.baseColorOpacity[k] / 255.0));
		for (int k = 0; k < 4; ++k) cases.push_back(F(HalfToFloat(g.normalRoughness[k])));
		for (int k = 0; k < 4; ++k) cases.push_back(F(g.specularAo[k] / 255.0));
		for (int k = 0; k < 4; ++k) cases.push_back(F(HalfToFloat(g.emissive[k])));
		const uint32_t offset = RecordOffset(0, index, kRecordCap);
		cases.push_back(offset);
		pool.resize((std::max)(pool.size(), static_cast<size_t>(BinWords(index + 1, kRecordCap))), 0u);
		for (size_t k = 0; k < e.record.size(); ++k) {
			pool[RecordWordAddress(offset, static_cast<uint32_t>(k))] = static_cast<uint32_t>(e.record[k]);
		}
	}

	// The GPU encoder's pixel as the targets would hold it.
	EncodedSurface GetEncoded(const uint32_t *w, const std::vector<uint32_t> &pool, uint32_t index) {
		EncodedSurface e;
		e.header = w[0];
		const auto u8 = [](uint32_t x) { return static_cast<uint8_t>(std::lround(std::clamp(D(x), 0.0, 1.0) * 255.0)); };
		for (int k = 0; k < 4; ++k) {
			e.guide.baseColorOpacity[k] = u8(w[1 + k]);
			e.guide.normalRoughness[k] = FloatToHalf(std::bit_cast<float>(w[5 + k]));
			e.guide.specularAo[k] = u8(w[9 + k]);
			e.guide.emissive[k] = FloatToHalf(std::bit_cast<float>(w[13 + k]));
		}
		const uint32_t offset = RecordOffset(0, index, kRecordCap);
		for (uint32_t k = 0; k < w[17]; ++k) {
			e.record.push_back(pool[RecordWordAddress(offset, k)]);
		}
		return e;
	}

	double SurfaceDifference(const RecordSurface &a, const RecordSurface &b) {
		double e = FormDifference(a.form, b.form) + Diff(a.emission, b.emission) / 64.0;
		for (size_t i = 0; i < a.extras.size() && i < b.extras.size(); ++i) {
			e = (std::max)(e, Diff(a.extras[i].normal, b.extras[i].normal));
			const std::vector<RecordExtension> &x = a.extras[i].extensions, &y = b.extras[i].extensions;
			if (x.size() != y.size()) {
				e = (std::max)(e, 1.0);
				continue;
			}
			for (size_t k = 0; k < x.size(); ++k) {
				// The kind's stored words (RecordExtensionWords of them) bit for bit; the strength by value.
				const uint32_t words = RecordExtensionWords(x[k].kind);
				const bool same = x[k].kind == y[k].kind && std::equal(x[k].words.begin(), x[k].words.begin() + words, y[k].words.begin());
				e = (std::max)({e, same ? 0.0 : 1.0, std::abs(x[k].strength - y[k].strength)});
			}
		}
		return e;
	}

	std::vector<RecordSurface> RecordSurfaces(const std::vector<Fixture> &fixtures) {
		std::vector<RecordSurface> out;
		Rng r(11);
		RandomOptions o;
		o.glints = true;
		o.normals = true;
		o.registered = g_registered;
		const char *limit = std::getenv("MATERIALS_SURFACE_COUNT");
		const uint32_t count = limit ? static_cast<uint32_t>(std::atoi(limit)) : 400u;
		for (uint32_t k = 0; k < count; ++k) {
			out.push_back(RandomSurface(r, o, 1 + r.I(4)));
		}
		for (const Fixture &f : fixtures) {
			if (limit) {
				break;
			}
			NormalForm form = f.form;
			if (form.closures.size() > kRecordMaxClosures) {
				form = ApplyFitPlan(BakedSlabTables(), form, f.program->fits.front().plan);
			}
			// Storage prunes zero weights (N3): the GPU encoder does it itself, the CPU's EncodeSurface takes a pruned form.
			std::vector<bool> zero;
			for (const NormalFormClosure &c : form.closures) {
				zero.push_back(!(c.weight > 0.0));
			}
			if (std::find(zero.begin(), zero.end(), true) != zero.end() && std::find(zero.begin(), zero.end(), false) != zero.end()) {
				form = PruneClosures(form, zero);
			}
			if (form.closures.size() <= kRecordMaxClosures) {
				out.push_back(AsSurface(form));
			}
		}
		return out;
	}

	void TestRecord(const std::vector<Fixture> &fixtures) {
		const std::vector<RecordSurface> surfaces = RecordSurfaces(fixtures);
		const uint32_t n = static_cast<uint32_t>(surfaces.size());
		// CPU encode, GPU decode and re-encode.
		std::vector<uint32_t> cases, pool;
		std::vector<EncodedSurface> cpu;
		for (uint32_t i = 0; i < n; ++i) {
			cpu.push_back(EncodeSurface(surfaces[i]));
			PutStored(cases, pool, cpu.back(), i);
		}
		const uint32_t stride = kFormWords + kStoredWords;
		const std::vector<uint32_t> out = Run(Shader(kDecode), cases, pool, {}, n * stride + BinWords(n, kRecordCap), n);
		const std::vector<uint32_t> outPool(out.begin() + n * stride, out.end());
		Worst decode, guide;
		uint32_t bitExact = 0;
		for (uint32_t i = 0; i < n; ++i) {
			const RecordSurface expect = DecodeSurface(cpu[i].header, cpu[i].guide, cpu[i].record);
			const RecordSurface got = GetForm(out.data() + i * stride);
			if (!SameStructure(expect.form, got.form)) {
				Fail(std::format("record {}: the GPU decodes another structure", i));
				continue;
			}
			decode.Add(SurfaceDifference(got, expect), std::to_string(i));
			const EncodedSurface again = GetEncoded(out.data() + i * stride + kFormWords, outPool, i);
			if (again.header != cpu[i].header) {
				Fail(std::format("record {}: re-encoded header {:08x}, CPU {:08x}", i, again.header, cpu[i].header));
			}
			if (again.record == cpu[i].record) {
				++bitExact;
			} else {
				// The re-encoding of a decoded record may move a normal's octahedral code by one; anything else is a failure.
				const RecordSurface twice = DecodeSurface(again.header, again.guide, again.record);
				if (!SameStructure(twice.form, expect.form) || SurfaceDifference(twice, expect) > 1.0e-4) {
					Fail(std::format("record {}: re-encoded record differs ({} vs {} words)", i, again.record.size(), cpu[i].record.size()));
				}
			}
			for (int k = 0; k < 4; ++k) {
				guide.Add(std::abs(int(again.guide.baseColorOpacity[k]) - int(cpu[i].guide.baseColorOpacity[k])) / 255.0, std::to_string(i));
				guide.Add(std::abs(int(again.guide.specularAo[k]) - int(cpu[i].guide.specularAo[k])) / 255.0, std::to_string(i));
			}
		}
		std::printf("record decode: %u pixels, decoded values within %.2g (%s), re-encoded records bit-exact %u/%u, guide within %.3g\n", n, decode.value,
					decode.where.c_str(), bitExact, n, guide.value);
		if (decode.value > 1.0e-5) {
			Fail(std::format("record decode: GPU values differ from the CPU decoder's by {:.3g} (case {})", decode.value, decode.where));
		}
		if (guide.value > 2.5 / 255.0) {
			Fail(std::format("record decode: the re-encoded guide moved by {:.3g}", guide.value));
		}

		// The pixels whose header says no closure has an extension: the decoder without the extension code gives the same form. A
		// kind that stored one without the header's bit would lose it here (D176).
		const std::vector<uint32_t> bare = Run(Shader(kDecode, {L"MATERIALS_RECORD_EXTENSIONS=0"}), cases, pool, {}, n * stride + BinWords(n, kRecordCap), n);
		uint32_t without = 0;
		for (uint32_t i = 0; i < n; ++i) {
			const RecordHeader header = DecodeRecordHeader(cpu[i].header);
			const bool extended = std::ranges::any_of(surfaces[i].extras, [](const RecordClosureExtras &x) { return !x.extensions.empty(); });
			if (!header.simple && header.extensions != extended) {
				Fail(std::format("record {}: the header's extensions bit is {}, a closure with one {}", i, header.extensions, extended));
			}
			if (header.simple || header.extensions) {
				continue;
			}
			++without;
			if (!std::equal(out.begin() + i * stride, out.begin() + i * stride + kFormWords, bare.begin() + i * stride)) {
				Fail(std::format("record {}: decoded differently without the extension code", i));
			}
		}
		std::printf("record decode without extensions: %u of %u pixels\n", without, n);
		if (without == 0 || without == n) {
			Fail("record decode without extensions: the cases have only one sort of pixel");
		}

		// GPU encode, CPU decode.
		std::vector<uint32_t> forms;
		for (const RecordSurface &s : surfaces) {
			PutForm(forms, s);
		}
		const std::vector<uint32_t> enc = Run(Shader(kEncode), forms, {}, {}, n * kStoredWords + BinWords(n, kRecordCap), n);
		const std::vector<uint32_t> encPool(enc.begin() + n * kStoredWords, enc.end());
		Worst encode;
		uint32_t headers = 0, words = 0;
		for (uint32_t i = 0; i < n; ++i) {
			const EncodedSurface got = GetEncoded(enc.data() + i * kStoredWords, encPool, i);
			headers += got.header == cpu[i].header ? 1u : 0u;
			words += got.record == cpu[i].record ? 1u : 0u;
			if (got.header != cpu[i].header) {
				Fail(std::format("encode {}: header {:08x}, CPU {:08x}", i, got.header, cpu[i].header));
				continue;
			}
			const RecordSurface a = DecodeSurface(got.header, got.guide, got.record);
			const RecordSurface b = DecodeSurface(cpu[i].header, cpu[i].guide, cpu[i].record);
			if (!SameStructure(a.form, b.form)) {
				Fail(std::format("encode {}: another structure", i));
				continue;
			}
			encode.Add(SurfaceDifference(a, b), std::to_string(i));
		}
		// Layout 13: the layer scales of a layered record, against the CPU encoder's.
		Worst scale;
		uint32_t scales = 0, fours = 0, foursOneCover = 0;
		for (uint32_t i = 0; i < n; ++i) {
			const EncodedSurface got = GetEncoded(enc.data() + i * kStoredWords, encPool, i);
			const RecordHeader header = DecodeRecordHeader(cpu[i].header);
			const size_t count = cpu[i].record.size();
			if (got.record.size() != count || header.simple) {
				continue;
			}
			size_t payload = header.closureCount + header.extraBases;
			for (uint32_t k = 0; k < header.closureCount; ++k) {
				payload += RecordClosureWords(static_cast<ClosureKind>((cpu[i].record[0] >> (10 + 5 * k)) & 31u));
			}
			size_t scaleWords = 0;
			if (!header.extensions) {
				scaleWords = count - payload; // they end the record
				fours += header.closureCount == 4 && scaleWords > 0 ? 1u : 0u;
				foursOneCover += header.closureCount == 4 && scaleWords == 7 ? 1u : 0u;
			} else if (header.closureCount == 2 || header.closureCount == 3) {
				const bool layered = std::ranges::any_of(CanonicalSurface(surfaces[i]).form.splits, [](const NormalFormSplit &x) { return x.kind == SplitKind::Layer; });
				scaleWords = !layered ? 0 : header.closureCount == 2 ? 2 : 4; // three may have eight
			}
			for (size_t w = payload; w < (std::min)(payload + scaleWords, count); ++w) {
				for (uint32_t shift : { 0u, 10u, 20u }) {
					const uint32_t a = (got.record[w] >> shift) & 1023u, b = (cpu[i].record[w] >> shift) & 1023u;
					scale.Add(std::abs(double(a) - double(b)) / 1023.0, std::format("{} word {}", i, w - payload));
					++scales;
				}
			}
		}
		std::printf("record encode: %u layer scale channels (%u records of four closures, %u with one cover), within %.3g (%s)\n", scales, fours, foursOneCover, scale.value, scale.where.c_str());
		if (scales == 0 || fours == 0 || scale.value > 4.0e-3) {
			Fail(std::format("record encode: a layer scale differs by {:.3g} ({})", scale.value, scale.where));
		}
		std::printf("record encode: %u pixels, headers equal %u/%u, records bit-equal %u/%u, decoded values within %.3g (%s)\n", n, headers, n, words, n,
					encode.value, encode.where.c_str());
		// One quantum of the coarsest field (10-bit sqrt space near 1: 2/1023) where float and double round differently.
		if (encode.value > 2.5e-3) {
			Fail(std::format("record encode: decoded values differ by {:.3g} (case {})", encode.value, encode.where));
		}
	}

	// --- Fit -------------------------------------------------------------------------------------------------------------

	struct FitCase {
		std::string name;
		RecordSurface surface;
		FitPlan plan;
	};

	void PutOps(std::vector<uint32_t> &aux, const FitPlan &plan) {
		aux.push_back(static_cast<uint32_t>(plan.ops.size()));
		for (uint32_t k = 0; k < kOpsPerCase; ++k) {
			const FitOp op = k < plan.ops.size() ? plan.ops[k] : FitOp{};
			aux.push_back(static_cast<uint32_t>(op.kind) | (op.first << 8) | (op.second << 16));
		}
	}

	NormalForm WithoutAnnotations(NormalForm f) {
		for (NormalFormClosure &c : f.closures) {
			c.basis = 0;
			if (!g_registered) {
				c.extensions.Clear();
			}
		}
		return f;
	}

	void TestFit(const std::vector<Fixture> &fixtures) {
		std::vector<FitCase> cases;
		Rng r(23);
		RandomOptions o;
		o.registered = g_registered;
		o.glints = g_registered; // --registered: the fit's extension merges, the kinds compared below
		const FitBudget budgets[] = {{4, 2, 96}, {2, 1, 48}, {1, 0, 36}, {3, 1, 0xffffffffu}, {2, 0, 64}};
		for (uint32_t k = 0; k < 140; ++k) {
			RecordSurface s = RandomSurface(r, o, 2 + r.I(6));
			const FitPlan plan = PlanFit(s.form, budgets[k % std::size(budgets)]);
			if (plan.ops.empty() || plan.ops.size() > kOpsPerCase) {
				continue;
			}
			cases.push_back({"random " + std::to_string(k), s, plan});
		}
		uint32_t fixturePlans = 0;
		for (const Fixture &f : fixtures) {
			if (f.registered) {
				continue;
			}
			std::vector<const ProgramFit *> fits;
			for (const ProgramFit &pf : f.program->fits) {
				fits.push_back(&pf);
			}
			fits.push_back(&f.program->surfaceLite);
			for (const ProgramFit *pf : fits) {
				if (pf->plan.ops.empty()) {
					continue;
				}
				cases.push_back({f.name + " " + pf->preset, AsSurface(f.form), pf->plan});
				++fixturePlans;
			}
		}
		std::vector<uint32_t> forms, aux;
		for (const FitCase &c : cases) {
			PutForm(forms, c.surface);
			PutOps(aux, c.plan);
		}
		const uint32_t n = static_cast<uint32_t>(cases.size());
		// MATERIALS_SURFACE_FIT_TRACE=<case index>: that case's MATERIALS_FIT_TRACE values (surfaceFit.hlsli), printed one per
		// line, for diffing devices (BR_GPU_TESTS_WARP).
		const char *traceCase = std::getenv("MATERIALS_SURFACE_FIT_TRACE");
		constexpr uint32_t kTraceWords = 8192;
		std::vector<std::wstring> fitDefines;
		if (traceCase) {
			fitDefines.push_back(L"MATERIALS_SURFACE_FIT_TRACE_CASE=" + std::to_wstring(std::atoi(traceCase)));
			fitDefines.push_back(L"MATERIALS_SURFACE_FIT_TRACE_BASE=" + std::to_wstring(n * kFormWords));
			fitDefines.push_back(L"MATERIALS_SURFACE_FIT_TRACE_WORDS=" + std::to_wstring(kTraceWords));
		}
		const std::vector<uint32_t> out = Run(Shader(kFit, fitDefines), forms, aux, {}, n * kFormWords + (traceCase ? kTraceWords : 0u), n);
		if (traceCase) {
			const uint32_t count = std::min(out[n * kFormWords], kTraceWords - 1u);
			std::printf("trace of case %s (%s): %u values\n", traceCase, cases[std::atoi(traceCase)].name.c_str(), count);
			for (uint32_t k = 0; k < count; ++k) {
				std::printf("T %u %.9g\n", k, D(out[n * kFormWords + 1u + k]));
			}
		}
		// The same plans as a compiler resolves them, the way the kernel runs them: the leaf functions are shared, so the forms agree.
		constexpr uint32_t kFitSteps = 32, kFitNodes = 32;
		std::vector<uint32_t> resolved;
		for (const FitCase &c : cases) {
			const ResolvedFit fit = ResolveFitPlan(c.surface.form, c.plan);
			if (fit.steps.size() > kFitSteps || fit.nodes.size() > kFitNodes) {
				Fail(std::format("fit {}: {} steps, {} nodes", c.name, fit.steps.size(), fit.nodes.size()));
				return;
			}
			resolved.push_back(static_cast<uint32_t>(fit.steps.size()));
			resolved.push_back(static_cast<uint32_t>(fit.root + 1));
			resolved.push_back(static_cast<uint32_t>(fit.nodes.size()));
			for (uint32_t k = 0; k < kFitNodes; ++k) {
				resolved.push_back(FitNodeWord(k < fit.nodes.size() ? fit.nodes[k] : FitNode{}));
			}
			for (uint32_t k = 0; k < kFitSteps; ++k) {
				const auto words = FitStepWords(k < fit.steps.size() ? fit.steps[k] : FitStep{});
				resolved.insert(resolved.end(), words.begin(), words.end());
			}
		}
		const std::vector<uint32_t> stepped =
			Run(Shader(kFit, {L"MATERIALS_SURFACE_FIT_STEPS=" + std::to_wstring(kFitSteps), L"MATERIALS_SURFACE_FIT_NODES=" + std::to_wstring(kFitNodes)}), forms,
				resolved, {}, n * kFormWords, n);
		double worstStep = 0.0;
		for (uint32_t i = 0; i < n; ++i) {
			const RecordSurface a = GetForm(out.data() + i * kFormWords), b = GetForm(stepped.data() + i * kFormWords);
			if (!SameStructure(a.form, b.form)) {
				Fail(std::format("fit {}: the resolved steps leave another structure", cases[i].name));
				continue;
			}
			const double d = SurfaceDifference(a, b);
			worstStep = std::max(worstStep, d);
			if (!(d <= 1.0e-4)) {
				Fail(std::format("fit {}: the resolved steps differ from the plan by {:.3g}", cases[i].name, d));
			}
		}
		std::printf("fit: %u plans as resolved steps within %.3g of the plans run over the form\n", n, worstStep);
		// The reference per case on all threads (org::materials::slab::ParallelFor); failures and the worst values are reduced in order.
		struct FitResult {
			NormalForm expect;
			RecordSurface got;
			bool same = false;
			double fe = 0.0, re = 0.0;
		};
		std::vector<FitResult> results(n);
		org::materials::slab::ParallelFor(n, [&](size_t i) {
			FitResult &x = results[i];
			x.expect = ApplyFitPlan(BakedSlabTables(), WithoutAnnotations(cases[i].surface.form), cases[i].plan);
			x.got = GetForm(out.data() + i * kFormWords);
			x.same = SameStructure(x.expect, x.got.form);
			for (size_t c = 0; x.same && g_registered && c < x.expect.closures.size(); ++c) {
				x.same = x.expect.closures[c].extensions == x.got.form.closures[c].extensions;
			}
			if (x.same) {
				x.fe = FormDifference(x.got.form, x.expect);
				// The response (NormalFormModel, milliseconds per form) on the fixtures and every third random case.
				x.re = i % 3 == 0 || cases[i].name.rfind("random", 0) != 0 ? ResponseDifference(x.got.form, x.expect, 8) : 0.0;
			}
		});
		Worst params, response;
		for (uint32_t i = 0; i < n; ++i) {
			const NormalForm &expect = results[i].expect;
			const RecordSurface &got = results[i].got;
			if (!results[i].same) {
				Fail(std::format("fit {}: the GPU's fitted structure differs ({} closures vs {})", cases[i].name, got.form.closures.size(), expect.closures.size()));
				continue;
			}
			const double fe = results[i].fe;
			const double re = results[i].re;
			if ((re > 5.0e-2 || fe > 5.0e-2) && std::getenv("MATERIALS_SURFACE_DEBUG") && response.value <= 5.0e-2 && params.value <= 5.0e-2) {
				std::printf("  fit %s: %s\n", cases[i].name.c_str(), cases[i].plan.Describe().c_str());
				Print("input", cases[i].surface.form);
				Print("cpu", expect);
				Print("gpu", got.form);
			}
			if ((fe > 1.0e-2 || re > 1.0e-2) && std::getenv("MATERIALS_SURFACE_DEBUG")) {
				std::printf("  fit [%u] %s (%s): parameters %.3g, response %.3g\n", i, cases[i].name.c_str(), cases[i].plan.Describe().c_str(), fe, re);
			}
			params.Add(fe, cases[i].name + " " + cases[i].plan.Describe());
			response.Add(re, cases[i].name);
		}
		// Plans that drop an extension kind before a merge (SlabFit.h DropExtension): the GPU's merged kinds must be the plan's.
		uint32_t dropsBeforeMerge = 0;
		for (const FitCase &c : cases) {
			for (size_t k = 0; k + 1 < c.plan.ops.size(); ++k) {
				dropsBeforeMerge += c.plan.ops[k].kind == FitOpKind::DropExtension && c.plan.ops[k + 1].kind == FitOpKind::Merge ? 1u : 0u;
			}
		}
		std::printf("fit: %u plans (%u fixture presets, %u extension drops before a merge), parameters within %.3g (%s), response within %.3g relative (%s)\n", n,
					fixturePlans, dropsBeforeMerge, params.value, params.where.c_str(), response.value, response.where.c_str());
		if (g_registered && dropsBeforeMerge == 0) {
			Fail("fit: no random plan drops an extension kind before a merge (dropping a third kind before a merge is not exercised)");
		}
		if (params.value > 1.0e-2 || response.value > 1.0e-2) {
			Fail(std::format("fit: GPU vs ApplyFitPlan parameters {:.3g}, response {:.3g}", params.value, response.value));
		}
	}

	// The pending Parameter-mode merge (MaterialsFitPendingMerge) against MaterialReference's: MergeClosures at weights 1 - m
	// and m, the target's crossing; the target keeps its weight, crossing, normal and glint.
	void TestPendingMerge() {
		Rng r(41);
		RandomOptions o;
		std::vector<uint32_t> targets, sources, weights;
		std::vector<std::pair<NormalFormClosure, NormalFormClosure>> pairs;
		std::vector<double> ms;
		const double fixed[] = {0.0, 1.0, 0.5};
		for (uint32_t k = 0; k < 192; ++k) {
			RecordSurface a = RandomSurface(r, o, 1), b = RandomSurface(r, o, 1);
			// Same kind (a Parameter-mode Mix of two Slab or two Fuzz closures).
			b.form.closures[0].parameters.kind = a.form.closures[0].parameters.kind;
			if (a.form.closures[0].parameters.kind == ClosureKind::Fuzz) {
				b = a;
				b.form.closures[0].parameters.diffuseAlbedo = Round(r.C());
				b.form.closures[0].parameters.roughness = Round(r.U(0.1, 1.0));
			}
			const double m = k < std::size(fixed) * 8 ? fixed[k % std::size(fixed)] : Round(r.U());
			PutForm(targets, a);
			PutForm(sources, b);
			weights.push_back(F(m));
			pairs.push_back({a.form.closures[0], b.form.closures[0]});
			ms.push_back(m);
		}
		const uint32_t n = static_cast<uint32_t>(pairs.size());
		const std::vector<uint32_t> out = Run(Shader(kMerge), targets, weights, sources, n * kFormWords, n);
		Worst worst;
		for (uint32_t i = 0; i < n; ++i) {
			NormalFormClosure a = pairs[i].first, b = pairs[i].second;
			a.weight = 1.0 - ms[i];
			b.weight = ms[i];
			b.crossing = a.crossing;
			NormalForm expect;
			expect.closures = {pairs[i].first};
			expect.closures[0].parameters = MergeClosures(BakedSlabTables(), a, b).parameters;
			if (expect.closures[0].parameters.hasMedium) {
				expect.closures[0].parameters.diffuseAlbedo = Splat(0.0); // the form rule (a medium slab has no diffuse lobe)
			}
			NormalForm got = GetForm(out.data() + i * kFormWords).form;
			got.splits.clear();
			if (std::getenv("MATERIALS_SURFACE_DEBUG") && FormDifference(got, expect) > 1.0e-3 && worst.value <= 1.0e-3) {
				NormalForm fa, fb;
				fa.closures = {pairs[i].first};
				fb.closures = {pairs[i].second};
				std::printf("  merge %u m=%g\n", i, ms[i]);
				Print("target", fa);
				Print("source", fb);
				Print("cpu", expect);
				Print("gpu", got);
			}
			worst.Add(FormDifference(got, expect), std::format("{} m={}", i, ms[i]));
		}
		std::printf("pending merges: %u pairs, parameters within %.3g of MergeClosures (%s)\n", n, worst.value, worst.where.c_str());
		if (worst.value > 1.0e-3) {
			Fail(std::format("pending merge: GPU vs MergeClosures {:.3g} ({})", worst.value, worst.where));
		}
	}

	// --- The kernel ----------------------------------------------------------------------------------------------------------

	// Every fixture program's generated file through materialKernel.hlsli's fitted kernel (MATERIALS_KERNEL_FIT): a compile check
	// and the DXIL instruction counts. Running it is stage 2's (the host). Overlays compose after evaluation (OP7.6: the compose
	// pass, TestCompose below), not in the kernel.
	void TestKernel(const std::vector<Fixture> &fixtures) {
		const std::filesystem::path root = std::filesystem::path(MATERIALS_SURFACE_OUTPUT_DIR);
		std::filesystem::create_directories(root / "MaterialsPrograms");
		struct Job {
			std::string name;
			GeneratedProgram generated;
			uint32_t fit = 0;
			std::string error;
		};
		std::vector<Job> jobs;
		uint32_t replanned = 0, plans = 0;
		for (const Fixture &f : fixtures) {
			if (f.registered) {
				continue;
			}
			Job j;
			j.name = f.name;
			j.generated = GenerateProgramHlsl(*f.program, Providers());
			if (!j.generated.ok) {
				Fail("kernel " + f.name + ": the generator failed");
				continue;
			}
			replanned += j.generated.fitReplanned ? 1u : 0u;
			plans += static_cast<uint32_t>(j.generated.fitPlans.size());
			std::ofstream(root / "MaterialsPrograms" / j.generated.fileName, std::ios::binary) << j.generated.source;
			jobs.push_back(std::move(j));
		}
		const auto wide = [](const std::string &x) { return std::wstring(x.begin(), x.end()); };
		const std::vector<std::wstring> includes = {SLAB_GPU_TEST_INCLUDE_DIR, MATERIALS_CODEGEN_DATA_DIR, root.wstring()};
		std::vector<std::future<void>> work;
		for (Job &j : jobs) {
			work.push_back(std::async(std::launch::async, [&] {
				try {
					std::vector<std::wstring> defines = {L"MATERIAL_PROGRAM_FILE=\"" + wide(j.generated.includePath) + L"\"",
														 L"MATERIAL_PROGRAM=" + wide(j.generated.ns), L"MATERIALS_KERNEL_FIT=1"};
					CompileComputeShader(MATERIALS_SURFACE_KERNEL_SHADER, includes, defines, &j.fit, L"cs_6_2");
				} catch (const std::exception &e) {
					j.error = e.what();
				}
			}));
		}
		for (auto &w : work) {
			w.get();
		}
		uint32_t maxFit = 0;
		std::string maxFitName;
		for (const Job &j : jobs) {
			if (!j.error.empty()) {
				Fail("kernel " + j.name + ": " + j.error.substr(0, 600));
				continue;
			}
			if (j.fit > maxFit) {
				maxFit = j.fit;
				maxFitName = j.name;
			}
			if (std::getenv("MATERIALS_SURFACE_DEBUG")) {
				std::printf("  kernel %s: %u closures, fit %u instructions\n", j.name.c_str(),
							static_cast<uint32_t>(j.generated.surface.closures.size()), j.fit);
			}
		}
		std::printf("kernel: %zu programs compiled (%u fit plans, %u replanned on the generated shape); DXIL instructions at most %u fitted (%s)\n",
					jobs.size(), plans, replanned, maxFit, maxFitName.c_str());
	}

	// --- Compose ---------------------------------------------------------------------------------------------------------

	// The synthetic overlay source: one closure, a dielectric slab or a fuzz.
	RecordSurface OverlaySource(bool fuzz) {
		RecordSurface s;
		NormalFormClosure c;
		if (fuzz) {
			c.parameters.kind = ClosureKind::Fuzz;
			c.parameters.diffuseAlbedo = {0.6, 0.5, 0.4};
			c.parameters.roughness = 0.6;
			c.parameters.f0 = Splat(0.0);
			c.parameters.f90 = Splat(0.0);
		} else {
			c.parameters.diffuseAlbedo = {0.3, 0.32, 0.35}; // wet grime
			c.parameters.f0 = Splat(0.04);
			c.parameters.f90 = Splat(1.0);
			c.parameters.roughness = 0.25;
			c.parameters.hasMedium = false;
		}
		c.weight = 1.0;
		s.form.closures = {c};
		s.extras.assign(1, {});
		return Rounded(s);
	}

	void TestCompose(const std::vector<Fixture> &fixtures) {
		struct Case {
			std::string name;
			RecordSurface program, source;
			OverlayOperator op;
			double weight, thickness;
			FitPlan programPlan, overlayPlan;
			bool endpointExact;
			int sweep = -1; // the dense sweep's group (OP7.1), after the main cases
		};
		std::vector<Case> cases;
		const double weights[] = {0.0, 1.0e-4, 0.5, 1.0 - 1.0e-4, 1.0};
		const BudgetPreset presets[] = {{"high", {4, 2, 96}}, {"medium", {2, 1, 48}}};
		uint32_t fixtureIndex = 0;
		for (const Fixture &f : fixtures) {
			if (f.registered || f.form.closures.size() + 1 > kMaxClosures) {
				continue;
			}
			// The source kind alternates over the fixtures (WARP time: each case composes and fits up to 8 closures).
			++fixtureIndex;
			for (const bool fuzz : {(fixtureIndex & 1u) != 0u}) {
				const RecordSurface source = OverlaySource(fuzz);
				for (const OverlayOperator op : {OverlayOperator::MixOver, OverlayOperator::LayerOver}) {
					for (const BudgetPreset &preset : presets) {
						const FitPlan programPlan = PlanFit(f.form, preset.budget);
						const FitPlan overlayPlan = PlanOverlayFit(f.form, source.form, op, preset.budget);
						if (programPlan.ops.size() > kOpsPerCase || overlayPlan.ops.size() > kOpsPerCase) {
							continue;
						}
						for (double w : weights) {
							cases.push_back({std::format("{} {} {} {} w={}", f.name, fuzz ? "fuzz" : "slab", op == OverlayOperator::MixOver ? "MixOver" : "LayerOver",
														 preset.name, w),
											 AsSurface(f.form), source, op, w, 0.3, programPlan, overlayPlan, overlayPlan.endpointExact});
						}
					}
				}
			}
		}
		// The dense sweep (OP7.1, §7.1 continuity): a few fixtures' high-preset plans at w = k / 16, both operators.
		const uint32_t mainCount = static_cast<uint32_t>(cases.size());
		constexpr uint32_t kSweepSteps = 16;
		int sweeps = 0;
		for (uint32_t i = 0; i < mainCount && sweeps < 6; i += static_cast<uint32_t>(std::size(weights))) {
			const Case &c = cases[i];
			if (c.name.find(" high ") == std::string::npos) {
				continue;
			}
			for (uint32_t k = 0; k <= kSweepSteps; ++k) {
				Case step = c;
				step.weight = static_cast<double>(k) / kSweepSteps;
				step.name = std::format("{} sweep {}/{}", c.name.substr(0, c.name.rfind(" w=")), k, kSweepSteps);
				step.sweep = sweeps;
				cases.push_back(std::move(step));
			}
			++sweeps;
		}
		std::vector<uint32_t> programs, sources, aux;
		for (const Case &c : cases) {
			PutForm(programs, c.program);
			PutForm(sources, c.source);
			aux.push_back(static_cast<uint32_t>(c.op));
			aux.push_back(F(c.weight));
			aux.push_back(F(c.thickness));
			PutOps(aux, c.programPlan);
			PutOps(aux, c.overlayPlan);
		}
		const uint32_t n = static_cast<uint32_t>(cases.size());
		const std::vector<uint32_t> out = Run(Shader(kCompose), programs, aux, sources, n * kFormWords, n);
		Worst params, endpoints, continuity;
		uint32_t exactPlans = 0, inexactPlans = 0;
		std::vector<NormalForm> got(n), cpu(n);
		for (uint32_t i = 0; i < n; ++i) {
			const Case &c = cases[i];
			const NormalForm program = WithoutAnnotations(c.program.form);
			NormalForm expect;
			const bool both = c.weight > 0.0 && !(c.op == OverlayOperator::MixOver && c.weight >= 1.0);
			if (!both) {
				// The runtime operators' branches (N10, N11): the side left whole, fitted with its own plan.
				const NormalForm whole = c.op == OverlayOperator::MixOver ? MixOver(program, c.source.form, c.weight)
																		  : LayerOver(program, c.source.form, c.weight, c.thickness);
				expect = c.weight <= 0.0 ? ApplyFitPlan(BakedSlabTables(), whole, c.programPlan) : whole;
			} else {
				expect = ApplyFitPlan(BakedSlabTables(), ComposeOverlay(program, c.source.form, c.op, c.weight, c.thickness), c.overlayPlan);
			}
			cpu[i] = expect;
			got[i] = GetForm(out.data() + i * kFormWords).form;
			if (!SameStructure(expect, got[i])) {
				Fail(std::format("compose {}: another structure ({} closures vs {})", c.name, got[i].closures.size(), expect.closures.size()));
				continue;
			}
			const double e = FormDifference(got[i], expect);
			(both ? params : endpoints).Add(e, c.name);
		}
		// Continuity at the endpoints: w = 1e-4 against w = 0 (and 1 - 1e-4 against 1 for MixOver), where the plan says it is exact.
		// The GPU's jump is judged against the CPU's own jump there (a CPU plan may jump; the GPU must not add to it).
		Worst cpuJump;
		constexpr uint32_t kWeights = static_cast<uint32_t>(std::size(weights));
		for (uint32_t i = 0; i + kWeights - 1 < mainCount; i += kWeights) {
			if (!cases[i].endpointExact) {
				++inexactPlans;
				continue;
			}
			++exactPlans;
			const auto jump = [&](uint32_t a, uint32_t b, const std::string &where) {
				const double reference = ResponseDifference(cpu[a], cpu[b]);
				cpuJump.Add(reference, where);
				continuity.Add((std::max)(0.0, ResponseDifference(got[a], got[b]) - reference), where);
			};
			jump(i + 1, i, cases[i].name);
			if (cases[i].op == OverlayOperator::MixOver) {
				jump(i + kWeights - 2, i + kWeights - 1, cases[i].name + " (w = 1)");
			}
		}
		std::printf("compose: the CPU's own largest endpoint jump on endpoint-exact plans %.3g (%s)\n", cpuJump.value, cpuJump.where.c_str());
		std::printf("compose: %u cases, endpoints within %.3g, interior within %.3g (%s), GPU jump beyond the CPU's at the endpoints %.3g over %u endpoint-exact plans "
					"(%u plans are not)\n",
					n, endpoints.value, params.value, params.where.c_str(), continuity.value, exactPlans, inexactPlans);
		if (endpoints.value > 1.0e-4) {
			Fail(std::format("compose: endpoints differ by {:.3g} ({})", endpoints.value, endpoints.where));
		}
		if (params.value > 1.0e-2) {
			Fail(std::format("compose: interior differs by {:.3g} ({})", params.value, params.where));
		}
		if (continuity.value > 2.0e-2) {
			Fail(std::format("compose: not continuous at an endpoint: {:.3g} ({})", continuity.value, continuity.where));
		}

		// Continuity over the sweep: each step's change, the GPU's beyond the CPU's (the plan is fixed per source, operator and
		// preset, so a step changes weights only). The CPU's own largest step is reported. A step to an endpoint counts only for
		// an endpoint-exact plan (the others jump there by construction: the endpoint is the side left whole).
		Worst sweepCpu, sweepCpuEndpoint, sweepGpu;
		for (uint32_t i = mainCount; i + 1 < n; ++i) {
			if (cases[i + 1].sweep != cases[i].sweep) {
				continue;
			}
			const bool endpoint = cases[i].weight <= 0.0 || cases[i + 1].weight >= 1.0;
			if (endpoint && !cases[i].endpointExact) {
				continue;
			}
			const double reference = AbsoluteResponseDifference(cpu[i], cpu[i + 1]);
			(endpoint ? sweepCpuEndpoint : sweepCpu).Add(reference, cases[i + 1].name);
			sweepGpu.Add((std::max)(0.0, AbsoluteResponseDifference(got[i], got[i + 1]) - reference), cases[i + 1].name);
		}
		std::printf("compose: sweep over %d plans (%u steps; |f cos| over the test directions): the CPU's largest interior step %.3g (%s), "
					"endpoint step %.3g (%s); the GPU's beyond the CPU's %.3g (%s)\n",
					sweeps, kSweepSteps, sweepCpu.value, sweepCpu.where.c_str(), sweepCpuEndpoint.value, sweepCpuEndpoint.where.c_str(), sweepGpu.value,
					sweepGpu.where.c_str());
		if (sweeps == 0) {
			Fail("compose: no sweep plan");
		}
		if (sweepGpu.value > 2.0e-2) {
			Fail(std::format("compose: a sweep step jumps beyond the CPU's by {:.3g} ({})", sweepGpu.value, sweepGpu.where));
		}

		// Energy (§7.1), at the interior weight (w = 0.5): the albedo of the composed and fitted surface (the GPU's) against MixOver's
		// weighted mean of its inputs' (the unfitted program and the source), or for LayerOver min(1, c A_source + A_program). The
		// average albedo (2 ∫ A(μ) μ dμ, 6-point Gauss-Legendre in μ) is at most the bound: the fit matches averages
		// (Materials_Fit.md §3). The directional albedo may exceed it by the fit's tested bound (§3's table, at most 0.109).
		Worst average, directional;
		const double nodes[] = {0.0337652429, 0.1693953068, 0.3806904070, 0.6193095930, 0.8306046932, 0.9662347571};
		const double gauss[] = {0.0856622462, 0.1803807865, 0.2339569673, 0.2339569673, 0.1803807865, 0.0856622462};
		const auto channel = [](Vec3 v, int k) { return k == 0 ? v.x : (k == 1 ? v.y : v.z); };
		std::vector<uint32_t> interior;
		for (uint32_t i = 0; i < mainCount; ++i) {
			if (cases[i].weight == 0.5 && SameStructure(cpu[i], got[i])) {
				interior.push_back(i);
			}
		}
		std::vector<std::array<double, 3>> excess(interior.size());
		const uint32_t kEnergyGrid = std::getenv("MATERIALS_SURFACE_ENERGY_GRID") ? static_cast<uint32_t>(std::atoi(std::getenv("MATERIALS_SURFACE_ENERGY_GRID"))) : 24u;
		org::materials::slab::ParallelFor(interior.size(), [&](size_t j) {
			const Case &c = cases[interior[j]];
			const NormalForm programForm = WithoutAnnotations(c.program.form);
			const NormalFormModel program(programForm), source(c.source.form), composed(got[interior[j]]),
				unfitted(ComposeOverlay(programForm, c.source.form, c.op, c.weight, c.thickness));
			double averages[4][3] = {}; // program, source, composed, composed before the fit; per channel
			double worstDirectional = -1.0;
			for (size_t q = 0; q < std::size(nodes); ++q) {
				const double mu = nodes[q];
				const Vec3 v = {std::sqrt(1.0 - mu * mu), 0.0, mu};
				const Vec3 a[4] = {program.DirectionalAlbedo(v, kEnergyGrid), source.DirectionalAlbedo(v, kEnergyGrid), composed.DirectionalAlbedo(v, kEnergyGrid),
								   unfitted.DirectionalAlbedo(v, kEnergyGrid)};
				for (int k = 0; k < 3; ++k) {
					for (int m = 0; m < 4; ++m) {
						averages[m][k] += 2.0 * gauss[q] * mu * channel(a[m], k);
					}
					const double bound = c.op == OverlayOperator::MixOver ? (1.0 - c.weight) * channel(a[0], k) + c.weight * channel(a[1], k)
																		  : (std::min)(1.0, c.weight * channel(a[1], k) + channel(a[0], k));
					worstDirectional = (std::max)(worstDirectional, channel(a[2], k) - bound);
				}
			}
			double worstAverage = -1.0, worstUnfitted = -1.0;
			for (int k = 0; k < 3; ++k) {
				const double bound = c.op == OverlayOperator::MixOver ? (1.0 - c.weight) * averages[0][k] + c.weight * averages[1][k]
																	  : (std::min)(1.0, c.weight * averages[1][k] + averages[0][k]);
				worstAverage = (std::max)(worstAverage, averages[2][k] - bound);
				worstUnfitted = (std::max)(worstUnfitted, averages[3][k] - bound);
			}
			excess[j] = {worstAverage, worstDirectional, worstUnfitted};
			if (std::getenv("MATERIALS_SURFACE_DEBUG") && worstAverage > 0.01) {
				std::string ops;
				for (const FitOp &op : c.overlayPlan.ops) {
					ops += std::format(" {} {},{}", FitOpKindName(op.kind), op.first, op.second);
				}
				std::printf("  energy %s: plan%s; average program %.4f source %.4f unfitted %.4f fitted %.4f (green)\n", c.name.c_str(), ops.c_str(),
							averages[0][1], averages[1][1], averages[3][1], averages[2][1]);
			}
		});
		// A plan that moves a closure across a cover (Sink, Fold) is not average-preserving: Materials_Fit.md §6 measures a sink
		// plan's albedo gain at +0.142 (MixOver(Layer(coat, dielectric), soil)) and folds at up to +0.31, against 0.002-0.1 for
		// merges. The 0.02 average bound holds for merge-only plans (the fit matches averages, §3); a plan with a cover move is held
		// to the fit's tested bound, as the directional albedo is (D46, OP7.6b: over_budget's fuzz MixOver plan sinks the source
		// under both covers and gains 0.063).
		Worst unfittedAverage, coverAverage;
		for (size_t j = 0; j < interior.size(); ++j) {
			const bool coverMove = std::ranges::any_of(cases[interior[j]].overlayPlan.ops, [](const FitOp &op) {
				return op.kind == FitOpKind::Sink || op.kind == FitOpKind::Fold;
			});
			(coverMove ? coverAverage : average).Add(excess[j][0], cases[interior[j]].name);
			directional.Add(excess[j][1], cases[interior[j]].name);
			unfittedAverage.Add(excess[j][2], cases[interior[j]].name);
		}
		std::printf("compose: energy: the unfitted composition's average albedo above the bound by at most %.3g (%s): the quadrature's floor\n",
					unfittedAverage.value, unfittedAverage.where.c_str());
		std::printf("compose: energy over %zu interior cases: average albedo above its bound by at most %.3g with merge-only plans (%s), %.3g with a "
					"cover move (%s); directional by %.3g (%s)\n",
					interior.size(), average.value, average.where.c_str(), coverAverage.value, coverAverage.where.c_str(), directional.value,
					directional.where.c_str());
		// The composition itself is exact (linear in w); a merge-only plan adds at most 0.011 on these fixtures (measured 2026-12-12,
		// OP7.1: a drop renormalizing the remaining weights), hence 0.02.
		if (unfittedAverage.value > 1.0e-9) {
			Fail(std::format("compose: the unfitted composition's average albedo is above its bound by {:.3g} ({})", unfittedAverage.value, unfittedAverage.where));
		}
		if (average.value > 2.0e-2) {
			Fail(std::format("compose: the average albedo is above its bound by {:.3g} ({})", average.value, average.where));
		}
		if (coverAverage.value > 0.11) {
			Fail(std::format("compose: the average albedo of a plan with a cover move is above its bound by {:.3g}, beyond the fit's tested bound ({})",
							 coverAverage.value, coverAverage.where));
		}
		if (directional.value > 0.11) {
			Fail(std::format("compose: the directional albedo is above its bound by {:.3g}, beyond the fit's tested bound ({})", directional.value, directional.where));
		}
	}

	// Overlay weight policies (OP7.1; ORGMaterials/OverlaySources.h): surfaceOverlayPolicy.hlsli against OverlayWeight over sweeps of
	// the distance, both policies, with and without a band. The weight is what the compose pass composes with, so its endpoints
	// (0 and 1 at the band's ends, the step without a band) are exact.
	void TestPolicy() {
		struct Case {
			org::materials::OverlayPolicy policy;
			float weight, offset, band, distance;
			std::array<float, 3> normal{0.0f, 1.0f, 0.0f}, view{0.0f, 1.0f, 0.0f};
		};
		std::vector<Case> cases;
		for (const float band : {0.0f, 0.1f, 10.0f}) {
			for (const float offset : {0.0f, -band, 0.25f}) {
				for (int k = 0; k <= 64; ++k) {
					const float d = -12.0f + 24.0f * static_cast<float>(k) / 64.0f;
					cases.push_back({org::materials::OverlayPolicy::Height, 1.0f, offset, band, d});
					cases.push_back({org::materials::OverlayPolicy::Height, 0.6f, offset, band, d * 0.05f});
				}
			}
		}
		for (const float w : {0.0f, 0.3f, 1.0f, 1.5f, -0.5f}) {
			cases.push_back({org::materials::OverlayPolicy::Constant, w, 0.0f, 1.0f, 3.0f});
		}
		// The band's ends exactly.
		cases.push_back({org::materials::OverlayPolicy::Height, 1.0f, 0.0f, 10.0f, 0.0f});
		cases.push_back({org::materials::OverlayPolicy::Height, 1.0f, 0.0f, 10.0f, 10.0f});
		// The view-depth policy (OP7.6b, R4): sloped sources, oblique and grazing views, views from below the source's plane.
		const auto unit = [](float x, float y, float z) {
			const float l = std::sqrt(x * x + y * y + z * z);
			return std::array<float, 3>{x / l, y / l, z / l};
		};
		const std::array<std::array<float, 3>, 4> normals{unit(0, 1, 0), unit(0.6f, 0.8f, 0), unit(-0.2f, 0.9f, 0.4f), unit(0.9f, 0.3f, 0.1f)};
		const std::array<std::array<float, 3>, 6> views{unit(0, 1, 0),	   unit(0.5f, 0.5f, 0.2f), unit(-0.3f, 0.2f, 0.9f),
														unit(1, 0.001f, 0), unit(0, -1, 0),		  unit(0.2f, -0.1f, 0.7f)};
		for (const auto &normal : normals) {
			for (const auto &view : views) {
				for (int k = 0; k <= 16; ++k) {
					const float d = -2.0f + 4.0f * static_cast<float>(k) / 16.0f;
					cases.push_back({org::materials::OverlayPolicy::ViewDepth, 1.0f, 0.0f, 1.0f, d, normal, view});
					cases.push_back({org::materials::OverlayPolicy::ViewDepth, 0.7f, -0.25f, 0.25f, d, normal, view});
					cases.push_back({org::materials::OverlayPolicy::Height, 1.0f, 0.0f, 1.0f, d, normal, view});
				}
			}
		}
		std::vector<uint32_t> words;
		for (const Case &c : cases) {
			words.insert(words.end(), {static_cast<uint32_t>(c.policy), std::bit_cast<uint32_t>(c.weight), std::bit_cast<uint32_t>(c.offset), std::bit_cast<uint32_t>(c.band),
									   0u, std::bit_cast<uint32_t>(c.distance)});
			for (const float x : c.normal) words.push_back(std::bit_cast<uint32_t>(x));
			for (const float x : c.view) words.push_back(std::bit_cast<uint32_t>(x));
		}
		const uint32_t n = static_cast<uint32_t>(cases.size());
		const std::vector<uint32_t> out = Run(Shader(kPolicy), words, {}, {}, n, n);
		Worst e;
		uint32_t exact = 0;
		for (uint32_t i = 0; i < n; ++i) {
			const Case &c = cases[i];
			const float cpu =
				org::materials::OverlayWeight(c.policy, c.weight, c.offset, c.band, org::materials::OverlayPolicyDistance(c.policy, c.distance, c.normal, c.view));
			const float gpu = std::bit_cast<float>(out[i]);
			exact += gpu == cpu ? 1u : 0u;
			e.Add(std::abs(static_cast<double>(gpu) - cpu), std::format("case {} (d {}, band {})", i, c.distance, c.band));
			// The endpoints are exact for a given distance; the view-depth distance is a division (DXIL's fdiv is not IEEE exact), so a
			// sample whose distance lands on the band's end may round either side by an ulp: held to the tolerance below instead.
			if (c.policy != org::materials::OverlayPolicy::ViewDepth && (cpu == 0.0f || cpu == 1.0f) && gpu != cpu) {
				Fail(std::format("policy {}: an endpoint differs (GPU {}, CPU {})", i, gpu, cpu));
			}
		}
		std::printf("policy: %u cases, %u bit-equal, within %.3g (%s)\n", n, exact, e.value, e.where.c_str());
		if (e.value > 1.0e-6) {
			Fail(std::format("policy: the GPU's weight differs from OverlayWeight by {:.3g} ({})", e.value, e.where));
		}
	}

	// Transmission through composition (Materials_Cutover.md stage 6b): a blended program's coverage C and occupied
	// transmittance U survive MaterialsComposeOverlay by slabCompose's rules, so an overlaid blended surface is not opaque. Mix
	// lerps C and U; a Layer of top t (the source, weighted w) over bottom b has C = Ct + Cb (1 - Ct) and
	// U = Ut (1 - Cb) + Ub (1 - Ct) + Ut Ub (SlabCompose.h CoverageStatistics).
	void TestComposeTransmission(const std::vector<Fixture> &fixtures) {
		const Fixture *base = nullptr;
		for (const Fixture &f : fixtures) {
			if (!f.registered && f.form.closures.size() + 1 <= kMaxClosures) {
				base = &f;
				break;
			}
		}
		if (!base) {
			Fail("compose transmission: no fixture");
			return;
		}
		struct Case {
			double programC;
			Vec3 programU;
			double sourceC;
			Vec3 sourceU;
			OverlayOperator op;
			double weight;
		};
		std::vector<Case> cases;
		for (const OverlayOperator op : {OverlayOperator::MixOver, OverlayOperator::LayerOver}) {
			for (const double w : {0.25, 0.5}) {
				cases.push_back({0.5, {0.1, 0.2, 0.3}, 1.0, Splat(0.0), op, w});  // an opaque overlay on a blended surface
				cases.push_back({0.4, Splat(0.0), 0.6, {0.3, 0.2, 0.1}, op, w}); // a tinted overlay on a plain blended surface
			}
		}
		std::vector<uint32_t> programs, sources, aux;
		const auto put = [](std::vector<uint32_t> &words, size_t at, double c, Vec3 u) {
			words[at + 4] = F(c);
			words[at + 9] = F(u.x), words[at + 10] = F(u.y), words[at + 11] = F(u.z);
		};
		for (const Case &c : cases) {
			const size_t at = programs.size();
			PutForm(programs, AsSurface(base->form));
			put(programs, at, c.programC, c.programU);
			PutForm(sources, OverlaySource(false));
			put(sources, at, c.sourceC, c.sourceU);
			aux.push_back(static_cast<uint32_t>(c.op));
			aux.push_back(F(c.weight));
			aux.push_back(F(0.3));
			PutOps(aux, FitPlan{});
			PutOps(aux, FitPlan{});
		}
		const uint32_t n = static_cast<uint32_t>(cases.size());
		const std::vector<uint32_t> out = Run(Shader(kCompose), programs, aux, sources, n * kFormWords, n);
		double worst = 0.0, mostCovered = 0.0;
		for (uint32_t i = 0; i < n; ++i) {
			const Case &c = cases[i];
			double C;
			Vec3 U;
			if (c.op == OverlayOperator::MixOver) {
				C = c.programC * (1.0 - c.weight) + c.sourceC * c.weight;
				U = c.programU * (1.0 - c.weight) + c.sourceU * c.weight;
			} else {
				const double ct = c.sourceC * c.weight, cb = c.programC;
				const Vec3 ut = c.sourceU * c.weight, ub = c.programU;
				C = ct + cb * (1.0 - ct);
				U = ut * (1.0 - cb) + ub * (1.0 - ct) + Vec3{ut.x * ub.x, ut.y * ub.y, ut.z * ub.z};
			}
			const uint32_t *w = out.data() + i * kFormWords;
			const double gotC = D(w[4]);
			const Vec3 gotU{D(w[9]), D(w[10]), D(w[11])};
			worst = (std::max)({worst, std::abs(gotC - C), std::abs(gotU.x - U.x), std::abs(gotU.y - U.y), std::abs(gotU.z - U.z)});
			mostCovered = (std::max)(mostCovered, gotC);
		}
		std::printf("compose transmission: %u cases, C and U within %.3g of slabCompose's rules, coverage at most %.3f\n", n, worst, mostCovered);
		if (worst > 1.0e-5) {
			Fail(std::format("compose transmission: C or U differs by {:.3g}", worst));
		}
		if (mostCovered >= 1.0) {
			Fail("compose transmission: an overlaid blended surface came out opaque");
		}
	}

	// MaterialsComposeOverlayClosure (the overlay form pass's, in place; Materials_Cutover.md D198) gives MaterialsComposeOverlay's form
	// word for word: node ids, links, weights, closures and transmission, for a source of one closure.
	void TestComposeClosure(const std::vector<Fixture> &fixtures) {
		std::vector<uint32_t> programs, sources, aux;
		uint32_t n = 0;
		size_t most = 0;
		const auto add = [&](const NormalForm &form) {
			if (form.closures.empty() || form.closures.size() + 1 > kMaxClosures) return;
			most = (std::max)(most, form.closures.size());
			for (const OverlayOperator op : {OverlayOperator::MixOver, OverlayOperator::LayerOver}) {
				for (const double w : {0.25, 0.5, 1.0}) {
					PutForm(programs, AsSurface(form));
					PutForm(sources, OverlaySource(false));
					aux.push_back(static_cast<uint32_t>(op));
					aux.push_back(F(w));
					aux.push_back(F(0.3));
					PutOps(aux, FitPlan{});
					PutOps(aux, FitPlan{});
					++n;
				}
			}
		};
		for (const Fixture &f : fixtures) {
			if (!f.registered) add(f.form);
		}
		if (n == 0) {
			Fail("compose closure: no fixture");
			return;
		}
		const std::vector<uint32_t> out = Run(Shader(kComposeClosure), programs, aux, sources, 2 * n * kFormWords, n);
		uint32_t different = 0;
		std::string first;
		for (uint32_t i = 0; i < n; ++i) {
			const uint32_t *general = out.data() + 2 * i * kFormWords;
			const uint32_t closures = kFormHead + kFormNode * kMaxNodes; // the first closure's word
			for (uint32_t k = 0; k < kFormWords; ++k) {
				// The nodes and closures past the form's are what the input held there (zeros here, the empty form in the pass).
				const bool used = k < kFormHead || (k < closures ? (k - kFormHead) / kFormNode < general[1] : (k - closures) / kFormClosure < general[0]);
				if (!used || general[k] == general[kFormWords + k]) continue;
				if (different++ == 0) first = std::format("case {} word {}: {:08x} vs {:08x}", i, k, general[k], general[kFormWords + k]);
			}
		}
		std::printf("compose closure: %u cases (programs of up to %zu closures), %u words differ %s\n", n, most, different, first.c_str());
		if (different != 0) {
			Fail(std::format("compose closure: {} words differ from MaterialsComposeOverlay's ({})", different, first));
		}
	}

	// --- Lighting ----------------------------------------------------------------------------------------------------------

	void TestLighting(const std::vector<Fixture> &fixtures) {
		std::vector<std::pair<std::string, RecordSurface>> surfaces;
		Rng r(31);
		RandomOptions o;
		o.registered = g_registered; // --registered: registered closures, their cover roles in tops
		for (uint32_t k = 0; k < 160; ++k) {
			o.fullTops = k % 4 == 0;
			surfaces.push_back({"random " + std::to_string(k), RandomSurface(r, o, 1 + r.I(4))});
		}
		for (double c : {1.0, 0.6}) {
			for (double m : {0.2, 0.5, 0.8}) {
				surfaces.push_back({std::format("coat over mix c={} m={}", c, m), CoatOverMix(c, m)});
			}
		}
		for (const Fixture &f : fixtures) {
			if (f.registered) {
				continue;
			}
			const NormalForm form = f.form.closures.size() > kRecordMaxClosures ? ApplyFitPlan(BakedSlabTables(), f.form, f.program->fits.front().plan) : f.form;
			RecordSurface s = AsSurface(form);
			for (RecordClosureExtras &e : s.extras) {
				e.extensions.clear(); // NormalFormModel has no glints
			}
			surfaces.push_back({f.name, s});
		}
		std::vector<uint32_t> cases, pool, dirs;
		std::vector<RecordSurface> decoded;
		for (uint32_t i = 0; i < surfaces.size(); ++i) {
			const EncodedSurface e = EncodeSurface(surfaces[i].second);
			PutStored(cases, pool, e, i);
			decoded.push_back(DecodeSurface(e.header, e.guide, e.record));
		}
		for (const auto &d : Directions()) {
			for (const Vec3 &v : d) {
				dirs.insert(dirs.end(), {F(v.x), F(v.y), F(v.z), 0u});
			}
		}
		const uint32_t n = static_cast<uint32_t>(surfaces.size());
		const uint32_t pairs = static_cast<uint32_t>(Directions().size());
		const std::vector<uint32_t> out = Run(Shader(kLight), cases, pool, dirs, n * pairs * 6, n);
		const auto cpuStart = std::chrono::steady_clock::now();
		// The reference per surface on all threads (org::materials::slab::ParallelFor), reduced in order.
		std::vector<double> errors(size_t(n) * pairs);
		std::vector<uint8_t> stateSum(n);
		org::materials::slab::ParallelFor(n, [&](size_t i) {
			const NormalFormModel model(decoded[i].form);
			stateSum[i] = DecodeRecordHeader(EncodeSurface(surfaces[i].second).header).stateSum ? 1u : 0u;
			for (uint32_t p = 0; p < pairs; ++p) {
				const auto &d = Directions()[p];
				const Vec3 expect = model.Evaluate(d[0], d[1]) * d[0].z;
				const uint32_t *w = out.data() + (i * pairs + p) * 6;
				const Vec3 got = Vec3{D(w[0]), D(w[1]), D(w[2])} + Vec3{D(w[3]), D(w[4]), D(w[5])};
				const double scale = (std::max)({expect.x, expect.y, expect.z}) + 0.02;
				errors[i * pairs + p] = Diff(got, expect) / scale;
			}
		});
		Worst worst;
		uint32_t stateSums = 0;
		for (uint32_t i = 0; i < n; ++i) {
			stateSums += stateSum[i];
			for (uint32_t p = 0; p < pairs; ++p) {
				if (errors[i * pairs + p] > worst.value) {
					worst.Add(errors[i * pairs + p], std::format("{} pair {}", surfaces[i].first, p));
				}
			}
		}
		if (std::getenv("MATERIALS_SURFACE_DEBUG")) {
			std::printf("  (CPU lighting %.1f s)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - cpuStart).count());
		}
		std::printf("lighting: %u surfaces (%u with the state-sum flag) x %u direction pairs, within %.3g relative (+0.02 floor) of NormalFormModel (%s)\n", n,
					stateSums, pairs, worst.value, worst.where.c_str());
		if (worst.value > 3.0e-2) {
			Fail(std::format("lighting: GPU vs NormalFormModel {:.3g} ({})", worst.value, worst.where));
		}

		// The deferred small class without extensions (deferred.hlsl DEFERRED_FORM_CLASS 3) lights its pixels as the general form does.
		const std::vector<uint32_t> smallOut = Run(Shader(kLight, {L"MATERIALS_FORM_MAX_CLOSURES=2", L"MATERIALS_RECORD_EXTENSIONS=0",
																L"MATERIALS_LIGHTING_EXTENSION_KINDS=0u"}),
												cases, pool, dirs, n * pairs * 6, n);
		Worst smallWorst;
		uint32_t smallCount = 0;
		for (uint32_t i = 0; i < n; ++i) {
			const RecordHeader header = DecodeRecordHeader(cases[size_t(i) * kStoredWords]);
			if (header.simple || header.extensions || header.closureCount > 2) {
				continue;
			}
			++smallCount;
			for (uint32_t w = 0; w < pairs * 6; ++w) {
				const double a = D(smallOut[(i * pairs * 6) + w]), b = D(out[(i * pairs * 6) + w]);
				smallWorst.Add(std::abs(a - b) / (std::abs(b) + 0.02), surfaces[i].first);
			}
		}
		std::printf("lighting, small class without extensions: %u surfaces, within %.3g of the general form (%s)\n", smallCount, smallWorst.value,
					smallWorst.where.c_str());
		if (smallCount == 0 || smallWorst.value > 1.0e-3) {
			Fail(std::format("lighting: the small class without extensions differs by {:.3g} over {} surfaces ({})", smallWorst.value, smallCount, smallWorst.where));
		}

		// Deferred's classes as they run, with and without the extension code: with the record's layer scales (layout 13) in place of computed ones. The
		// records are encoded again from their decoded surfaces, so both sides start from the same rounded closures: an F0 near 1 leaves so
		// little for the diffuse that its rounding alone moves a scale by more than the scale's own.
		std::vector<uint32_t> storedCases, storedPool;
		for (uint32_t i = 0; i < n; ++i) {
			const EncodedSurface e = EncodeSurface(surfaces[i].second);
			PutStored(storedCases, storedPool, EncodeSurface(DecodeSurface(e.header, e.guide, e.record)), i);
		}
		for (const auto &[closures, extensions] : std::initializer_list<std::pair<const wchar_t *, bool>>{{L"MATERIALS_FORM_MAX_CLOSURES=2", false},
				 {L"MATERIALS_FORM_MAX_CLOSURES=3", false}, {L"MATERIALS_FORM_MAX_CLOSURES=4", false}, {L"MATERIALS_FORM_MAX_CLOSURES=3", true}}) {
			const uint32_t most = static_cast<uint32_t>(closures[std::wstring_view(closures).size() - 1] - L'0');
			std::vector<std::wstring> defines{closures, L"MATERIALS_STORED_LAYER_SCALES=1"};
			if (!extensions) {
				defines.insert(defines.end(), {L"MATERIALS_RECORD_EXTENSIONS=0", L"MATERIALS_LIGHTING_EXTENSION_KINDS=0u"});
			}
			const std::vector<uint32_t> stored = Run(Shader(kLight, defines),
													 storedCases, storedPool, dirs, n * pairs * 6, n);
			Worst storedWorst;
			uint32_t storedCount = 0;
			for (uint32_t i = 0; i < n; ++i) {
				const RecordHeader header = DecodeRecordHeader(cases[size_t(i) * kStoredWords]);
				if (header.simple || (header.extensions && !extensions) || header.closureCount > most) {
					continue;
				}
				++storedCount;
				for (uint32_t w = 0; w < pairs * 6; ++w) {
					const double a = D(stored[(i * pairs * 6) + w]), b = D(out[(i * pairs * 6) + w]);
					storedWorst.Add(std::abs(a - b) / (std::abs(b) + 0.02), surfaces[i].first);
				}
			}
			std::printf("lighting with stored layer scales, up to %u closures%s: %u surfaces, within %.3g of the general form (%s)\n", most,
						extensions ? " and extensions" : "", storedCount,
						storedWorst.value, storedWorst.where.c_str());
			if (storedCount == 0 || storedWorst.value > 1.0e-2) {
				Fail(std::format("lighting: stored layer scales differ by {:.3g} over {} surfaces ({})", storedWorst.value, storedCount, storedWorst.where));
			}
		}
	}

	// C7 (OP5 stage 8): the path tracer's sampling over stored surfaces. Per surface and view, on the GPU: the integral of f cos
	// by the sampler (value / pdf) and by quadrature over the sphere, the pdf's integral, the quadrature directions the sampler
	// cannot reach, and reciprocity. Every closure lies on +z, so f is the response over the cosine at +z.
	void TestSampling(const std::vector<Fixture> &fixtures) {
		// MATERIALS_SURFACE_SAMPLING_SCALE divides the samples and directions (a quick look on WARP).
		const uint32_t scale = std::getenv("MATERIALS_SURFACE_SAMPLING_SCALE") ? static_cast<uint32_t>(std::atoi(std::getenv("MATERIALS_SURFACE_SAMPLING_SCALE"))) : 1u;
		const uint32_t kSamples = 512 / scale, kQuadrature = 2048 / scale, kChunks = 16;
		std::vector<std::pair<std::string, RecordSurface>> surfaces;
		Rng r(37);
		RandomOptions o;
		for (uint32_t k = 0; k < 32; ++k) {
			o.fullTops = k % 4 == 0;
			surfaces.push_back({"random " + std::to_string(k), RandomSurface(r, o, 1 + r.I(4))});
		}
		for (double c : {1.0, 0.6}) {
			for (double m : {0.2, 0.8}) {
				surfaces.push_back({std::format("coat over mix c={} m={}", c, m), CoatOverMix(c, m)});
			}
		}
		for (const Fixture &f : fixtures) {
			if (f.registered) {
				continue;
			}
			const NormalForm form = f.form.closures.size() > kRecordMaxClosures ? ApplyFitPlan(BakedSlabTables(), f.form, f.program->fits.front().plan) : f.form;
			RecordSurface s = AsSurface(form);
			for (RecordClosureExtras &e : s.extras) {
				e.extensions.clear(); // the glint modulates f; the sampler ignores it, so it is checked live, not here
			}
			surfaces.push_back({f.name, s});
		}
		std::vector<uint32_t> cases, pool, views;
		std::vector<RecordSurface> decoded;
		for (uint32_t i = 0; i < surfaces.size(); ++i) {
			const EncodedSurface e = EncodeSurface(surfaces[i].second);
			PutStored(cases, pool, e, i);
			decoded.push_back(DecodeSurface(e.header, e.guide, e.record));
		}
		for (double z : {0.9, 0.5, 0.15}) {
			const double s = std::sqrt(1.0 - z * z);
			views.insert(views.end(), {F(0.6 * s), F(0.8 * s), F(z), 0u});
		}
		const uint32_t n = static_cast<uint32_t>(surfaces.size());
		const uint32_t viewCount = static_cast<uint32_t>(views.size() / 4);
		const uint32_t threads = n * viewCount * kChunks;
		const std::vector<uint32_t> out = Run(Shader(kSample, {std::format(L"MATERIALS_SURFACE_TEST_SAMPLES={}", kSamples),
															   std::format(L"MATERIALS_SURFACE_TEST_QUADRATURE={}", kQuadrature),
															   std::format(L"MATERIALS_SURFACE_TEST_CHUNKS={}", kChunks)}),
											  cases, pool, views, size_t(threads) * 12, threads);
		const auto luminance = [](Vec3 c) { return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z; };
		// Reciprocity through the lighting mode, each pair both ways: kReciprocity upper directions l per view, on a Fibonacci spiral.
		// NormalFormModel's own at the same pairs: the model is reciprocal, the Slab BSDF's GGX multiple-scattering compensation
		// included since OP9.3b.
		constexpr uint32_t kReciprocity = 16;
		std::vector<std::pair<Vec3, Vec3>> reciprocityPairs; // (l, v), per view
		for (uint32_t v = 0; v < viewCount; ++v) {
			const Vec3 view{D(views[v * 4]), D(views[v * 4 + 1]), D(views[v * 4 + 2])};
			for (uint32_t k = 0; k < kReciprocity; ++k) {
				const double z = 0.05 + 0.95 * (k + 0.5) / kReciprocity, phi = 2.39996323 * k, r = std::sqrt((std::max)(1.0 - z * z, 0.0));
				reciprocityPairs.push_back({Round(Vec3{r * std::cos(phi), r * std::sin(phi), z}), view});
			}
		}
		std::vector<uint32_t> pairDirs;
		for (const auto &[l, v] : reciprocityPairs) {
			pairDirs.insert(pairDirs.end(), {F(l.x), F(l.y), F(l.z), 0u, F(v.x), F(v.y), F(v.z), 0u});
			pairDirs.insert(pairDirs.end(), {F(v.x), F(v.y), F(v.z), 0u, F(l.x), F(l.y), F(l.z), 0u});
		}
		const uint32_t pairCount = static_cast<uint32_t>(pairDirs.size() / 8);
		const std::vector<uint32_t> lit = Run(Shader(kLight), cases, pool, pairDirs, size_t(n) * pairCount * 6, n);
		const auto relative = [](Vec3 a, Vec3 b) {
			const double scale = (std::max)({a.x, a.y, a.z, b.x, b.y, b.z}) + 0.02;
			return (std::max)({std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z)}) / scale;
		};
		std::vector<double> gpuReciprocity(size_t(n) * viewCount, 0.0), cpuReciprocity(size_t(n) * viewCount, 0.0);
		org::materials::slab::ParallelFor(n, [&](size_t i) {
			const NormalFormModel model(decoded[i].form);
			for (uint32_t p = 0; p < reciprocityPairs.size(); ++p) {
				const auto &[l, v] = reciprocityPairs[p];
				const uint32_t *a = lit.data() + (i * pairCount + 2 * p) * 6, *b = lit.data() + (i * pairCount + 2 * p + 1) * 6;
				const Vec3 forward = (Vec3{D(a[0]), D(a[1]), D(a[2])} + Vec3{D(a[3]), D(a[4]), D(a[5])}) * (1.0 / l.z);
				const Vec3 backward = (Vec3{D(b[0]), D(b[1]), D(b[2])} + Vec3{D(b[3]), D(b[4]), D(b[5])}) * (1.0 / v.z);
				double &g = gpuReciprocity[i * viewCount + p / kReciprocity];
				double &c = cpuReciprocity[i * viewCount + p / kReciprocity];
				g = (std::max)(g, relative(forward, backward));
				c = (std::max)(c, relative(model.Evaluate(l, v), model.Evaluate(v, l)));
			}
		});
		Worst bias, furnace, pdfMass, reciprocity, modelReciprocityWorst, reciprocityExcess;
		double pdfLow = 2.0;
		std::string pdfLowWhere;
		uint32_t compared = 0, missed = 0;
		for (uint32_t i = 0; i < n; ++i) {
			// The quadrature resolves lobes of roughness 0.4 and up; sharper surfaces are checked by the furnace bound alone.
			double roughness = 1.0;
			for (const NormalFormClosure &c : decoded[i].form.closures) {
				if (c.weight > 0.0) {
					roughness = (std::min)(roughness, c.parameters.roughness);
				}
			}
			for (uint32_t v = 0; v < viewCount; ++v) {
				Vec3 sampled{}, quadrature{};
				double squares = 0.0, pdfIntegral = 0.0;
				for (uint32_t chunk = 0; chunk < kChunks; ++chunk) {
					const uint32_t *w = out.data() + ((size_t(i) * viewCount + v) * kChunks + chunk) * 12;
					sampled = sampled + Vec3{D(w[0]), D(w[1]), D(w[2])};
					squares += D(w[3]);
					quadrature = quadrature + Vec3{D(w[6]), D(w[7]), D(w[8])};
					pdfIntegral += D(w[9]);
					missed += w[10];
				}
				sampled = sampled * (1.0 / kSamples);
				const double mean = luminance(sampled);
				const double sigma = std::sqrt((std::max)(squares / kSamples - mean * mean, 0.0) / kSamples);
				const std::string where = std::format("{} view {}", surfaces[i].first, v);
				furnace.Add((std::max)({sampled.x, sampled.y, sampled.z}) - 4.0 * sigma, where);
				reciprocity.Add(gpuReciprocity[i * viewCount + v], where);
				modelReciprocityWorst.Add(cpuReciprocity[i * viewCount + v], where);
				reciprocityExcess.Add(gpuReciprocity[i * viewCount + v] - cpuReciprocity[i * viewCount + v], where);
				if (roughness >= 0.4) {
					++compared;
					const double q = luminance(quadrature);
					bias.Add(std::abs(mean - q) / (5.0 * sigma + 0.01 * q + 1.0e-3), where);
					pdfMass.Add(pdfIntegral, where);
					if (pdfIntegral < pdfLow) {
						pdfLow = pdfIntegral;
						pdfLowWhere = where;
					}
				}
			}
		}
		std::printf("sampling: %u surfaces x %u views, %u samples, %u quadrature directions; %u pairs rough enough to compare\n", n, viewCount, kSamples,
					kQuadrature, compared);
		std::printf("  sampled against quadrature: worst |difference| / (5 sigma + 1%% + 1e-3) %.3g (%s)\n", bias.value, bias.where.c_str());
		std::printf("  white furnace: largest sampled albedo channel less 4 sigma %.4f (%s)\n", furnace.value, furnace.where.c_str());
		std::printf("  pdf integral: %.4f to %.4f (%s; %s)\n", pdfLow, pdfMass.value, pdfLowWhere.c_str(), pdfMass.where.c_str());
		std::printf("  quadrature directions with f cos > 0 and pdf 0: %u\n", missed);
		std::printf("  reciprocity, largest relative difference: GPU %.3g (%s), NormalFormModel %.3g (%s); GPU beyond the model %.3g (%s)\n",
					reciprocity.value, reciprocity.where.c_str(), modelReciprocityWorst.value, modelReciprocityWorst.where.c_str(), reciprocityExcess.value,
					reciprocityExcess.where.c_str());
		// A device that runs the shader wrongly can return zeros, which pass every bound above.
		if (compared == 0 || pdfLow < 0.9) {
			Fail(std::format("sampling: the pdf integrates to {:.4f} ({}): the shader did not run as written", pdfLow, pdfLowWhere));
		}
		if (bias.value > 1.0) {
			Fail(std::format("sampling: sampled integral differs from quadrature, {:.3g} of the bound ({})", bias.value, bias.where));
		}
		if (furnace.value > 1.02) {
			Fail(std::format("sampling: white furnace albedo {:.4f} ({})", furnace.value, furnace.where));
		}
		if (pdfMass.value > 1.02) {
			Fail(std::format("sampling: pdf integrates to {:.4f} ({})", pdfMass.value, pdfMass.where));
		}
		if (missed > 0) {
			Fail(std::format("sampling: {} quadrature directions with f cos > 0 the sampler cannot reach", missed));
		}
		// Reciprocity with a limit: every surface, metals and fuzz included, since OP9.3b's reciprocal compensation (before it,
		// metals were left out: Turquin's compensation reached 0.56 on a rough metal), to the CPU kinds' 1e-3 (worst 3.9e-7); the
		// GPU must add none of its own.
		if (reciprocity.value > 1.0e-3) {
			Fail(std::format("sampling: GPU lighting not reciprocal: {:.3g} ({})", reciprocity.value, reciprocity.where));
		}
		if (reciprocityExcess.value > 3.0e-2) {
			Fail(std::format("sampling: GPU lighting less reciprocal than NormalFormModel by {:.3g} ({})", reciprocityExcess.value, reciprocityExcess.where));
		}
	}

	// N8: emission at V.
	void TestEmission() {
		const uint32_t pairs = static_cast<uint32_t>(Directions().size());
		std::vector<std::pair<std::string, RecordSurface>> emitting;
		Rng re(37);
		RandomOptions oe;
		oe.emission = true;
		for (uint32_t k = 0; k < 120; ++k) {
			emitting.push_back({"random " + std::to_string(k), RandomSurface(re, oe, 1 + re.I(6))});
		}
		std::vector<uint32_t> forms, views;
		for (const auto &s : emitting) {
			PutForm(forms, s.second);
		}
		for (const auto &d : Directions()) {
			views.insert(views.end(), {F(d[1].x), F(d[1].y), F(d[1].z), 0u});
		}
		const uint32_t m = static_cast<uint32_t>(emitting.size());
		const std::vector<uint32_t> eo = Run(Shader(kEmission), forms, {}, views, m * pairs * 3, m * pairs);
		const std::vector<uint32_t> et = Run(Shader(kEmission, {L"MATERIALS_SURFACE_TEST_EMISSION_TREE=1"}), forms, {}, views, m * pairs * 3, m * pairs);
		// Node-id sums on every form; the canonical tree's (MaterialsTreeEmissionAt) on pruned forms of at most 4 closures.
		// The reference per form on all threads (org::materials::slab::ParallelFor), reduced in order.
		std::vector<double> errors(size_t(m) * pairs), treeErrors(size_t(m) * pairs);
		std::vector<uint8_t> isTree(m);
		org::materials::slab::ParallelFor(m, [&](size_t i) {
			const NormalForm &form = emitting[i].second.form;
			const NormalFormModel model(form);
			bool tree = form.closures.size() <= 4;
			for (const NormalFormClosure &c : form.closures) {
				tree = tree && c.weight > 0.0;
			}
			isTree[i] = tree ? 1u : 0u;
			for (uint32_t p = 0; p < pairs; ++p) {
				const Vec3 expect = model.Emission(Directions()[p][1]);
				const double scale = (std::max)({expect.x, expect.y, expect.z}) + 0.02;
				const uint32_t *w = eo.data() + (i * pairs + p) * 3;
				const uint32_t *wt = et.data() + (i * pairs + p) * 3;
				errors[i * pairs + p] = Diff(Vec3{D(w[0]), D(w[1]), D(w[2])}, expect) / scale;
				treeErrors[i * pairs + p] = Diff(Vec3{D(wt[0]), D(wt[1]), D(wt[2])}, expect) / scale;
			}
		});
		Worst emission, treeEmission;
		uint32_t treeForms = 0;
		for (uint32_t i = 0; i < m; ++i) {
			treeForms += isTree[i];
			for (uint32_t p = 0; p < pairs; ++p) {
				emission.Add(errors[i * pairs + p], emitting[i].first);
				if (isTree[i]) {
					treeEmission.Add(treeErrors[i * pairs + p], emitting[i].first);
				}
			}
		}
		std::printf("emission (N8): %u forms x %u views, within %.3g relative of NormalFormModel::Emission (%s); canonical tree, %u forms: "
					"within %.3g (%s)\n",
					m, pairs, emission.value, emission.where.c_str(), treeForms, treeEmission.value, treeEmission.where.c_str());
		if (emission.value > 3.0e-2) {
			Fail(std::format("emission: GPU vs NormalFormModel {:.3g} ({})", emission.value, emission.where));
		}
		if (treeForms == 0 || treeEmission.value > 3.0e-2) {
			Fail(std::format("emission: canonical tree vs NormalFormModel {:.3g} over {} forms ({})", treeEmission.value, treeForms, treeEmission.where));
		}
	}

	// --- Cost --------------------------------------------------------------------------------------------------------------

	void ReportCost() {
		struct Variant {
			const char *name;
			std::vector<std::wstring> defines;
		};
		const Variant variants[] = {{"simple", {L"MATERIALS_SURFACE_TEST_SIMPLE=1"}},
									{"small", {L"MATERIALS_FORM_MAX_CLOSURES=2"}},
									{"general", {L"MATERIALS_FORM_MAX_CLOSURES=4"}}};
		std::printf("cost (DXIL instructions, cs_6_0): ");
		for (const Variant &v : variants) {
			uint32_t one = 0, two = 0;
			std::vector<std::wstring> d1 = v.defines, d2 = v.defines;
			d1.push_back(L"MATERIALS_SURFACE_TEST_LIGHTS=1");
			d2.push_back(L"MATERIALS_SURFACE_TEST_LIGHTS=2");
			Shader(kCost, d1, &one);
			Shader(kCost, d2, &two);
			std::printf("%s: %u with one light, +%u per light; ", v.name, one, two - one);
		}
		std::printf("\n");
	}

} // namespace

int main(int argc, char **argv) {
	const char *only = std::getenv("MATERIALS_SURFACE_TESTS");
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--only" && i + 1 < argc) {
			only = argv[++i];
		} else if (a == "--mtlx-libraries" && i + 1 < argc) {
			g_args.mtlxLibraries = argv[++i];
		} else if (a == "--orgmlib" && i + 1 < argc) {
			g_args.orgmlib = argv[++i];
		} else if (a == "--registered") {
			g_registered = true;
		} else {
			g_args.fixtures.push_back(a);
		}
	}
	const auto start = std::chrono::steady_clock::now();
	std::filesystem::path generated;
	try {
		if (g_registered) {
			// The kinds, then the generated dispatch and their HLSL under the prefixes it includes them by.
			example_kinds::RegisterExampleKinds({});
			test_kinds::RegisterTestKinds();
			RegisterClosureKind(ThinMediumKind(), kind_modules::kMaterials);
			CloseKindRegistration();
			generated = std::filesystem::temp_directory_path() / std::format("MaterialsSurfaceGpuTests-{}", GetCurrentProcessId());
			const auto write = [](const std::filesystem::path &path, const std::string &text) {
				std::filesystem::create_directories(path.parent_path());
				std::ofstream out(path, std::ios::binary | std::ios::trunc);
				out << text;
				if (!out) {
					throw std::runtime_error("cannot write " + path.string());
				}
			};
			const auto read = [](const std::filesystem::path &path) {
				std::ifstream in(path, std::ios::binary);
				if (!in) {
					throw std::runtime_error("cannot read " + path.string());
				}
				return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			};
			write(generated / "MaterialsKinds" / "slabRegisteredKinds.hlsli", GenerateRegisteredKindsHlsl());
			for (const char *name : {"externalDiffuse.hlsli", "externalTwoTone.hlsli", "exampleBrush.hlsli"}) {
				write(generated / "ExampleKindsShaders" / name, read(std::filesystem::path(EXAMPLE_KINDS_SHADER_DIR) / name));
			}
			for (const char *name : {"testRipple.hlsli", "testVeil.hlsli"}) {
				write(generated / "TestKinds" / name, read(std::filesystem::path(TEST_KINDS_SHADER_DIR) / name));
			}
			g_kindsInclude = generated.wstring();
		}
		// --registered runs on random forms alone.
		const std::vector<Fixture> fixtures = g_args.mtlxLibraries.empty() || g_registered ? std::vector<Fixture>{} : LoadFixtures();
		std::printf("fixtures: %zu materials with a fitted surface\n", fixtures.size());
		// --only (or MATERIALS_SURFACE_TESTS) record,fit,compose,lighting,cost runs a subset; ctest runs one per test, each well
		// under 60 s.
		const auto run = [&](const char *name) {
			if (std::getenv("MATERIALS_SURFACE_DEBUG")) {
				std::printf("  (%.1f s before %s)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), name);
			}
			return only == nullptr || std::strstr(only, name) != nullptr;
		};
		if (run("record")) TestRecord(fixtures);
		if (run("fit")) {
			TestFit(fixtures);
			TestPendingMerge();
		}
		if (run("compose")) TestCompose(fixtures);
		if (run("compose")) TestComposeTransmission(fixtures);
		if (run("compose") && !g_registered) TestComposeClosure(fixtures);
		if (run("compose")) TestPolicy();
		if (run("lighting")) TestLighting(fixtures);
		if (run("sampling")) TestSampling(fixtures);
		if (run("emission")) TestEmission();
		if (run("cost")) ReportCost();
		if (run("kernel")) TestKernel(fixtures);
	} catch (const std::exception &e) {
		std::fprintf(stderr, "MaterialsSurfaceGpuTests: %s\n", e.what());
		g_failures.push_back(e.what());
	}
	if (!generated.empty()) {
		std::error_code ec;
		std::filesystem::remove_all(generated, ec);
	}
	const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	std::printf("MaterialsSurfaceGpuTests: %zu failures (%.1f s)\n", g_failures.size(), seconds);
	return g_failures.empty() ? EXIT_SUCCESS : EXIT_FAILURE;
}
