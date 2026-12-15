#pragma once

// The surface normal form (docs/material/Materials_Normal_Form.md, the normative text; Materials_Overhaul_Plan.md §6.1, §7.1):
// a CPU prototype at f64. A surface tree of Mix, Weight and Layer over slabs flattens to a list of weighted closures and a
// table of binary splits (the tree's Mix and Layer nodes with their area weights; Weight nodes fold into the weights). Each
// closure keeps its path of splits. The cover groups of the plan are derived from that: one group per Layer split, whose
// cover expression is the split's top subtree read as a sum (Mix) / product (Layer) / leaf (a closure's interface).
//
// Light-time attenuation of closure i (the doc's rule N4): with its chain of groups G_1..G_n (the Layer splits it lies
// beneath) and their tops T_k,
//     A_i(L, V) = w_i * sum over joint states s of the tops T_1..T_n of P(s) * prod over present cover leaves c of
//                 tau_c(L) tau_c(V) g_c(below_c | s, i)
// g_c is the cover's interreflection (SlabCompose.h CoverInterreflection), from the albedo beneath c given the state and
// given i present. That is exact against the enumerated-path reference (EnumeratedSurfaceReference below) for every closure
// that has nothing beneath it; for a closure that lies over a random context (a coat over a mixed base, itself under a
// cover) g sees that context's conditional mean. The two cheaper rules are kept for comparison: ClosureAndCover (a product
// of per-group sums, g given i and c present) and MeanField (g from the unconditional mean beneath the cover: today's
// SlabCompose and slabSurface.hlsli rule).
//
// MixOver and LayerOver are the run-time operators of plan §7.1 as operations on two forms. Each equals flattening the
// composed graph (a new root split), so the run-time result is the compile-time result.

#include <array>
#include <cstdint>
#include <vector>

#include "SlabCore/SlabCompose.h"
#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabMath.h"
#include "SlabCore/SlabReference.h"

namespace slab {

	enum class SplitKind : uint8_t {
		Mix = 0,   // the two sides are exclusive alternatives
		Layer = 1, // side 0 (the top) lies over side 1 (the bottom); the sides are independent
	};

	// A binary node of the surface tree. weight is its area weight from the root (the product of the Mix and Weight
	// weights above it).
	struct NormalFormSplit {
		SplitKind kind = SplitKind::Mix;
		double weight = 1.0;
	};

	struct NormalFormStep {
		uint32_t split = 0;
		uint8_t side = 0; // Mix: 0 is a, 1 is b. Layer: 0 is the top, 1 the bottom.
	};

	struct NormalFormClosure {
		// The slab's parameters as ComposeSurface emits them: a medium slab has no diffuse lobe, a fuzz slab no emission.
		SlabParameters parameters;
		double weight = 0.0;   // area weight from the root
		// The distance its medium is crossed when it is part of a cover: the thickness of the nearest Layer whose top holds
		// it. Negative while it lies in no top (LayerOver then gives it the new Layer's thickness).
		double crossing = -1.0;
		std::vector<NormalFormStep> path; // root first
		// Shape annotations the fit's record size reads (Materials_Storage_Layout.md §7); lighting ignores them. basis: which
		// distinct normal the closure uses (equal ids, one normal); extensions: the kinds of the extensions it carries, in order
		// (their payloads are storage's, RecordClosureExtras).
		uint32_t basis = 0;
		ExtensionKindList extensions;
	};

	struct NormalForm {
		std::vector<NormalFormClosure> closures;
		std::vector<NormalFormSplit> splits;
		double occlusion = 1.0; // the graph's ambient occlusion (SlabGraph::ambientOcclusion), 1 when absent
	};

	struct FlattenOptions {
		// Shannon expansion on a weight value read by two co-present operators (the doc's rule N6). Off: such masks are
		// composed as independent.
		bool expandCorrelatedMasks = true;
	};

	// Flattens a graph's surface tree at one shading point. A DAG node reached through two parents is two instances. The
	// graph must be valid.
	NormalForm FlattenSurface(const SlabGraph& graph, const TexelSampler& sampler, const FlattenOptions& options = {});

	// Run-time composition (plan §7.1). w = 0 returns base and w = 1 other, unchanged (branches). LayerOver's top covers
	// `coverage` of the base, its media crossed over `thickness` meters.
	NormalForm MixOver(const NormalForm& base, const NormalForm& other, double w);
	NormalForm LayerOver(const NormalForm& base, const NormalForm& top, double coverage, double thickness);

	// Root coverage and occupied transmittance at normal incidence, from the form alone (equal to ComposeStatistics).
	CoverageStatistics NormalFormStatistics(const NormalForm& form);

	struct NormalFormCounts {
		uint32_t closures = 0;
		uint32_t splits = 0;
		uint32_t groups = 0;          // Layer splits: cover groups
		uint32_t coverReferences = 0; // sum over groups of the cover leaves in its top
		uint32_t maxChain = 0;        // the most groups above one closure
		uint32_t chainStates = 0;     // sum over closures of the joint states of their chains (ChainStates terms per light)
		uint32_t interreflections = 0; // g values ChainStates resolves per pixel
	};
	NormalFormCounts CountNormalForm(const NormalForm& form);

	enum class InterreflectionContext : uint8_t {
		ChainStates = 0,     // normative: joint states of the chain, g given the state and the closure
		ClosureAndCover = 1, // product of per-group sums, g given the closure and the cover present
		MeanField = 2,       // product of per-group sums, g from the unconditional mean beneath the cover
	};

	// The form's response, built once per shading point like SurfaceReference.
	class NormalFormModel {
	public:
		explicit NormalFormModel(NormalForm form, InterreflectionContext context = InterreflectionContext::ChainStates);

		// The BSDF value, not multiplied by the cosine; local frame, every closure's normal on +z.
		Vec3 Evaluate(Vec3 l, Vec3 v) const;
		// Emission at V, every closure's emission attenuated by its chain at V (the doc's rule N8).
		Vec3 Emission(Vec3 v) const;
		// The rejected alternative of item 18: the same attenuation taken at normal incidence, folded once.
		Vec3 EmissionAtNormalIncidence() const;
		// Integral of Evaluate cos over the hemisphere, by each closure's importance sampling (Slab closures).
		Vec3 DirectionalAlbedo(Vec3 v, uint32_t gridSize = 96) const;
		// Closure i's attenuation per lobe, its weight included.
		LobeValues ClosureTransfer(size_t closure, double muL, double muV) const;

		const NormalForm& Form() const { return m_form; }

	private:
		// A product term of the attenuation: a sum over states, each a probability and the present cover leaves with their g.
		struct State {
			double probability = 0.0;
			std::vector<std::pair<uint32_t, CoverScale>> leaves; // (closure whose interface it is, g)
		};
		using Factor = std::vector<State>;

		bool IsKindClosure(size_t closure) const { return m_form.closures[closure].parameters.kind != ClosureKind::Slab; }
		LobeValues Attenuation(size_t closure, double muL, double muV, bool emission) const;

		NormalForm m_form;
		std::vector<SlabReferenceModel> m_models; // per closure
		std::vector<CoverModel> m_covers;         // per closure: its interface as a cover, present
		std::vector<std::vector<Factor>> m_factors; // per closure
	};

	// The enumerated-path reference (the semantics the normal form is checked against): every distinct weight value read
	// by a reachable Mix or Weight is one Bernoulli variable, as in EnumerateCoverageStatistics. Each assignment leaves a
	// stack of slabs, which is composed as a chain of single-slab Layers, outermost first, each slab crossed over the
	// thickness of the nearest Layer whose top held it, and lit by ComposeSurface and SurfaceReference. The response is the
	// probability-weighted sum over assignments. Fails past maxVariables.
	class EnumeratedSurfaceReference {
	public:
		static bool Build(const SlabGraph& graph, const TexelSampler& sampler, EnumeratedSurfaceReference& out, uint32_t maxVariables = 16);

		Vec3 Evaluate(Vec3 l, Vec3 v) const;
		Vec3 Emission(Vec3 v) const;
		size_t PathCount() const { return m_paths.size(); }

	private:
		struct Path {
			double probability = 0.0;
			SurfaceReference reference;
		};
		std::vector<Path> m_paths;
	};

} // namespace slab
