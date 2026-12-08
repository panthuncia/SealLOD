#pragma once

// The slab compiler (docs/material/Slab_Implementation_Plan.md P2.4-P2.7): from an authored, validated graph to a bounded
// program per quality tier, with the diagnostics and the report that say what happened.
//
// Stages, in order:
//   1. Validate (SlabValidate.h). Errors stop compilation.
//   2. Optimize: values are rebuilt with common subexpressions shared and every all-constant operation folded; texture
//      bindings that name the same texture with the same interpretation merge, so their samples merge too (a sample is
//      shared only when texture, channels, UV set and transform all match). Surface nodes are simplified:
//        - exact endpoints, when CompileOptions::pruneEndpoints: Weight(A, 1) = A, Weight(A, 0) = nothing,
//          Mix(A, B, 0) = A, Mix(A, B, 1) = B, and a Layer whose top covers fully (C = 1) and transmits nothing hides its
//          bottom. A pruned endpoint is part of the program: an instance edit that moves the constant off it needs a
//          recompile. Without pruning, the same graph keeps those nodes and edits stay instance-only.
//        - nothing propagates: Mix(nothing, B, m) = Weight(B, m), Layer(nothing, B) = B, Weight(nothing) = nothing.
//        - Weight(Weight(A, u), v) = Weight(A, u v) and Mix(A, A, m) = A.
//        - correlated masks: Layer(Weight(X, w), Weight(Y, w)) = Weight(Layer(X, Y), w), and the same for Mix. These are
//          exact; other correlations stay composed as independent (SlabCompose.h).
//   3. Expand the DAG into a tree: a node reached through two parents is two contextual instances (guide §4.1), each
//      counted against kMaxExpandedSurfaceNodes. The GPU composer walks a tree.
//   4. Visibility: the root coverage, built as a value expression, is what alpha test and blending read. It must fit
//      the visibility slice: at most kMaxVisibilityTextureSamples texture samples.
//   5. Tiers: for each closure budget (1, 2, 4) the tree is simplified until its closures fit: first the deepest Mix of
//      two compatible slabs is merged (parameters blended by area, roughness in alpha^2 space), then the deepest Layer
//      of two slabs is fitted to one slab (below), then any Mix. Coverage, alpha and emitted energy are preserved
//      exactly by every merge; what is lost is recorded. Each tier is matched to a template and its directional-albedo
//      error against the full surface is measured with the f64 reference.
//
// The layer fit (the lowest tier's approximation of a coat): over the coated area, the base is seen through the coat
//   twice at normal incidence, tt = ((1 - F0_c) T_c(1))^2, with the cover's interreflection g (SlabCompose.h
//   CoverInterreflection, the coat's mean albedo taken as F0_c), so diffuse = albedo_b tt g_d, F0 = F0_c + F0_b tt g_s,
//   F90 = F90_c + F90_b tt g_s (clamped), roughness = the coat's, emission = e_c + e_b (1 - F0_c) T_c(1). The base's specular
//   lobe keeps its energy but takes the coat's shape. An opaque top is a Mix with its coverage.

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabProgram.h"
#include "SlabCore/SlabValidate.h"

namespace slab {

	// Contextual instances after DAG expansion; past this the graph is rejected (UnboundedExpansion).
	inline constexpr uint32_t kMaxExpandedSurfaceNodes = 64;
	// Texture samples the root coverage may read: the visibility slice's alpha test samples one texture.
	inline constexpr uint32_t kMaxVisibilityTextureSamples = 1;
	// Closure budgets of the quality tiers.
	inline constexpr std::array<uint32_t, 3> kClosureTiers = { 1, 2, 4 };
	// Storage per closure beyond the first (plan P3.5): closure 0 lives in the V1 targets, each further closure is one
	// 16-byte extension plane, and every slab pixel has a 4-byte header.
	inline constexpr uint32_t kSlabHeaderBytes = 4;
	inline constexpr uint32_t kSlabExtraClosureBytes = 16;

	struct CompileOptions {
		uint32_t maxClosures = 4;     // the highest tier compiled
		bool pruneEndpoints = true;   // see stage 2
		double acceptableError = 0.2; // a tier whose albedo error exceeds this is not acceptable
		// Supplies texels for measuring tier error; null samples every texture as mid grey (0.5, 0.5, 0.5, 1).
		TexelSampler errorSampler;
	};

	struct TierResult {
		uint32_t maxClosures = 0;
		SlabGraph graph;
		ProgramInfo program;
		uint32_t closureCount = 0;
		uint32_t bytesPerPixel = 0;      // header plus extension planes
		std::vector<std::string> merges; // each merge or fit, with the node it replaced
		std::vector<std::string> lost;   // features a merge dropped
		double albedoError = 0.0;        // max over views and channels of |albedo - full| / max(full, 0.02)
		double coverageError = 0.0;      // |root coverage - full|, at the error sampler's texels
		bool acceptable = false;         // has a template and albedoError <= acceptableError
	};

	struct CompileResult {
		bool valid = false;                 // passed validation and expansion
		SlabGraph surface;                  // optimized and expanded to a tree
		std::vector<Diagnostic> diagnostics;
		std::vector<std::string> notes;     // what the optimizer did
		uint32_t contextualInstances = 0;   // nodes expansion added
		ValueId visibilityCoverage = kInvalidId; // in `surface`
		uint32_t visibilityTextureSamples = 0;
		uint32_t basisCount = 0;            // distinct shading bases (normal inputs) among the closures
		std::vector<TierResult> tiers;      // one per kClosureTiers entry up to maxClosures
		int selectedTier = -1;              // the highest acceptable tier; -1 means the declared fallback
	};

	CompileResult CompileSurface(const SlabGraph& graph, const CompileOptions& options = {});

	// The stages, for tests and tools. Each takes and returns a valid graph.
	SlabGraph OptimizeGraph(const SlabGraph& graph, bool pruneEndpoints, std::vector<std::string>* notes = nullptr);
	SlabGraph ExpandToTree(const SlabGraph& graph, uint32_t* addedInstances = nullptr);
	// Appends the root coverage as a value and returns it.
	ValueId AppendCoverageValue(SlabGraph& graph);
	TierResult SimplifyToTier(const SlabGraph& tree, uint32_t maxClosures);

	// Slab leaves reachable from the root, counted per instance.
	uint32_t CountClosures(const SlabGraph& graph);
	// Distinct normal inputs among the reachable slabs (the geometric normal counts as one).
	uint32_t CountBases(const SlabGraph& graph);
	// Distinct texture samples a value reads.
	uint32_t CountTextureSamples(const SlabGraph& graph, ValueId value);

	// The P2.7 report for one material: source topology, optimizer actions, visibility, each tier's template, closures,
	// bytes, sample count, merges, losses and error, the selected tier or the fallback, and the diagnostics.
	// templateInstructions, when given, supplies the worst-case instruction count of a template's shader (0 = unknown).
	std::string FormatCompileReport(const SlabGraph& source, const CompileResult& result,
		const std::function<uint32_t(ProgramTemplate)>& templateInstructions = {});

} // namespace slab
