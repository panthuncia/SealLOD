#pragma once

// The budget fit (docs/material/Materials_Fit.md, the normative text; Materials_Overhaul_Plan.md §6.4, §7.1, §16 item 9): a
// CPU prototype at f64 over the normal form (SlabNormalForm.h). It has three parts.
//
//   1. Leaf rules. MergeClosures(a, b) replaces two exclusive alternatives (closures in one Mix cluster: the leaves reached
//      from one node through Mix splits only, which share their chain of covers) by one closure of weight wa + wb.
//      ToSlab(c) projects any closure kind onto a Slab closure. FoldCover(t, b) replaces a top leaf t lying over a base leaf
//      b by one slab. Each keeps coverage and the occupied transmittance U = C T at normal incidence exactly. Each is
//      exact at its endpoints (a weight of 0 returns the other input unchanged, as a branch) and continuous in the weights.
//      MergeClosures is symmetric. The directional albedo of a merge is at most the weighted mean of its inputs' plus the
//      bound SlabFitTests measures (its hemispherical average is at most the mean by construction).
//
//   2. Plans. A FitPlan is a list of operations on node ids of a form's split tree, computed by PlanFit from the form's
//      shape only: closure kinds, the medium flag, the split kinds and the paths. Never from a weight value. Applying it
//      (ApplyFitPlan) at any weights therefore gives a result continuous in every weight. PlanOverlayFit plans a (program,
//      overlay source) pair from the two shapes (OD19), with operations that leave both run-time endpoints exact.
//
//   3. Measurement. SlabFitTests measures each plan against EnumeratedSurfaceReference and prints the fit error table.
//
// Not in the normal form yet, so only the rules exist here: per-closure normals (MergeNormals) and the extensions' payloads
// (MergeExtensions; the form carries only their kinds, NormalFormClosure::extensions). The fit never reads or writes emission (it is folded before the fit, Materials_Normal_Form.md N8); the
// closures' emission fields are merged by area only so that a form keeps a meaningful value.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "SlabCore/SlabGlint.h"
#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabMath.h"
#include "SlabCore/SlabNormalForm.h"
#include "SlabCore/SlabRecord.h"
#include "SlabCore/SlabTables.h"

namespace slab {

	// --- Leaf rules ------------------------------------------------------------------------------------------------------

	// The one-way transmittance at normal incidence of a closure as a leaf of the form (what NormalFormStatistics counts for
	// it): a medium slab's T(1) over its crossing distance, a fuzz's 1 - A(1) (SlabTables.h), 0 for an opaque closure.
	Vec3 LeafTransmittanceOf(const SlabTables& tables, const NormalFormClosure& c);

	// Two exclusive alternatives as one closure; a.weight and b.weight are the area weights. Same kind: area-weighted
	// parameters (roughness in alpha^2 = r^4), then F90 (F0 where F90 clamps) and the diffuse albedo solved so the result's
	// average albedos equal the inputs' weighted means. Different kinds: ToSlab of each, then as Slab, matched to the inputs'
	// own average albedos (not their ToSlab's). The medium
	// flag is the inputs' OR, with the area-weighted leaf transmittance (so U is kept). The path is a's.
	NormalFormClosure MergeClosures(const SlabTables& tables, const NormalFormClosure& a, const NormalFormClosure& b);

	// Any closure as a Slab closure: the identity for Slab. Other kinds: roughness from the kind's Shape; F0 and F90 so the
	// specular albedo matches the kind's at normal incidence and its hemispherical average; the diffuse albedo so the
	// diffuse albedo matches at normal incidence, or the kind's diffuse average where that is lower (never more energy than the
	// kind). A Fuzz closure becomes a clear medium slab (T = 1), so as a cover it
	// transmits what the fuzz did at normal incidence. Registered kinds go through FromBase, then the same.
	NormalFormClosure ToSlab(const SlabTables& tables, const NormalFormClosure& c);

	// How FoldCover sets the folded slab's roughness.
	enum class FoldRoughness : uint8_t {
		EnergyWeighted = 0, // alpha^2 weighted by the two specular contributions' albedo at normal incidence (default)
		Top = 1,            // the top's (the compiler's layer fit, SlabCompiler.h)
	};

	// The leaf that replaces a base leaf b when a top leaf t folds into it. layerWeight is the Layer's area weight,
	// baseShare the part of the top-alone area this base leaf takes (1 / the base leaves the top is spread over), and
	// basePresence the base's total presence beneath the Layer (the sum of the base leaves' weights over layerWeight).
	// The result is the area-weighted merge of three states: t over b (the layer fit: the base seen twice through t's
	// transmission at normal incidence, with t's interreflection g), b alone, and its share of t alone.
	NormalFormClosure FoldCover(const SlabTables& tables, const NormalFormClosure& top, const NormalFormClosure& base, double layerWeight,
		double basePresence, double baseShare, FoldRoughness roughness = FoldRoughness::EnergyWeighted);

	// Rules for what the normal form does not carry yet.
	// Normals: n = normalize(wa na + wb nb); the variance lost widens the GGX alpha^2 by 2 (1 - |m|) / |m|, m the
	// area-weighted mean of the unit normals (Toksvig).
	struct MergedNormal {
		Vec3 normal;
		double alpha2 = 0.0;
	};
	MergedNormal MergeNormals(Vec3 na, Vec3 nb, double wa, double wb, double alpha2);
	// Extensions (Materials_Fit.md §2): S' = 1 + strength (S - 1), so a Distribution extension's mean stays 1. A merge of two
	// closures' extensions: an extension of a kind both carry keeps the first's payload (a glint's lattice is not merged)
	// with the area-weighted strength; one only an input carries keeps its payload with its strength weighted by that
	// input's area (the other's is the smooth lobe, strength 0). In a's order, then b's. Past kMaxExtensionsPerClosure the
	// heavier (area-weighted strength) are kept, in that order; a fit plan never reaches that case (it drops what would not fit
	// before the merge, FitOpKind::DropExtension). A weight of 0 returns the other input unchanged.
	std::vector<RecordExtension> MergeExtensions(const std::vector<RecordExtension>& a, const std::vector<RecordExtension>& b, double wa, double wb);

	// --- Shapes, budgets and plans ---------------------------------------------------------------------------------------

	// The record size is storage layout 8's (Materials_Storage_Layout.md §7): 4n (the shape word and n - 1 fraction words) + 16 per
	// Slab + 8 per Fuzz + 16 + 16 or 32 per registered kind (its RecordWords) + 4 per extra basis (distinct NormalFormClosure::basis
	// beyond the first) + 16 per extension unit + 4 for the extension table (used when an extension is not a glint or a closure
	// has two). One Slab closure without an extension counts as the simple pixel: no record (the fit cannot see whether F90 is
	// derived; every budget's cap is at least 20 B, so that does not change a plan).
	uint32_t FitRecordBytes(const NormalForm& form);

	struct FitBudget {
		uint32_t closures = 4;
		uint32_t covers = 2; // closures that lie in some Layer's top
		uint32_t recordBytes = 0xffffffffu;
	};

	struct FitCounts {
		uint32_t closures = 0;
		uint32_t covers = 0;
		uint32_t recordBytes = 0;
		uint32_t extensions = 0; // storage holds at most kRecordMaxExtensions
		bool Within(const FitBudget& b) const {
			return closures <= b.closures && covers <= b.covers && recordBytes <= b.recordBytes && extensions <= kRecordMaxExtensions;
		}
	};
	FitCounts CountFit(const NormalForm& form);

	enum class FitOpKind : uint8_t {
		Merge = 0, // first and second are closures of one Mix cluster; second is merged into first and removed
		Fold = 1,  // first is a Layer whose top is one closure: the top folds into every base leaf; a Layer bottom is
		           // rotated first (Layer(t, Layer(T, B)) = Layer(Layer(t, T), B)) and t folds into T
		Sink = 2,  // first is a closure and second a Layer of the same Mix cluster: the closure moves into the Layer's bottom
		// Drops closure first's extension at index second (later ones move down; its interface's rule: a Distribution
		// extension goes to strength 0, the smooth lobe; a Fresnel or Frame one would bake into the closure). Plans emit it in
		// two places: before a Merge whose union of the two closures' extension kinds would pass kMaxExtensionsPerClosure, for
		// the second closure's kinds that would not fit (highest index first), so the merge's shape (UnionExtensionKinds) and
		// its values (MergeExtensions) keep the same kinds (W78); and as the first of the byte cap's two last resorts
		// (Materials_Storage_Layout.md §7), only while the record is over its cap (or holds more than kRecordMaxExtensions
		// extensions), on the closure's last extension. The other last resort, after it, is ToSlab of a registered kind's closure.
		DropExtension = 3,
		ToSlab = 4,
	};
	const char* FitOpKindName(FitOpKind kind);

	// Node ids are the split tree's: closure i is node i, split s is node (closures + s), in the form the plan was made for.
	// A Sink adds one Mix split, with the next free id.
	struct FitOp {
		FitOpKind kind = FitOpKind::Merge;
		uint32_t first = 0;
		uint32_t second = 0;
		uint32_t cost = 0; // the heuristic class it was chosen in (Materials_Fit.md §4)
	};

	struct FitPlan {
		std::vector<FitOp> ops;
		FitCounts before;
		FitCounts after;
		bool withinBudget = false;  // after.Within(budget)
		bool endpointExact = true;  // overlay plans: both run-time endpoints are reproduced exactly
		std::string Describe() const;
	};

	struct FitPlanOptions {
		FoldRoughness foldRoughness = FoldRoughness::EnergyWeighted;
	};

	// The plan for one form over budget. Reads only the shape; weights are ignored.
	FitPlan PlanFit(const NormalForm& shape, const FitBudget& budget);

	// For tests and tools: every operation the generic planner considers after `prefix` (best first), and the counts after
	// `prefix`. PlanFit takes the first one each step.
	std::vector<FitOp> FitCandidates(const NormalForm& shape, const std::vector<FitOp>& prefix, const FitBudget& budget, FitCounts* counts = nullptr);

	enum class OverlayOperator : uint8_t { MixOver = 0, LayerOver = 1 };

	// The plan for MixOver(program, source, w) or LayerOver(program, source, c, d), from the two shapes. It numbers nodes as
	// the composed form does (MixOver: the program's closures first; LayerOver: the source's first). Source-first: only
	// operations that touch a source closure and vanish as the source's weight goes to 0 or the program's goes to 0, so
	// w -> 0 gives the program and w -> 1 the source. When none applies the generic plan finishes the job and endpointExact
	// is false.
	FitPlan PlanOverlayFit(const NormalForm& programShape, const NormalForm& sourceShape, OverlayOperator op, const FitBudget& budget);

	// The composed form, as the kernel builds it (MixOver or LayerOver of SlabNormalForm.h without their endpoint branches,
	// so the shape does not depend on w).
	NormalForm ComposeOverlay(const NormalForm& program, const NormalForm& source, OverlayOperator op, double weight, double thickness);

	// Applies a plan to a form of the shape it was made for.
	NormalForm ApplyFitPlan(const SlabTables& tables, const NormalForm& form, const FitPlan& plan, const FitPlanOptions& options = {});

	// Flattens like FlattenSurface but keeps closures and splits of weight 0, so the result's shape is the program's and does
	// not depend on weight values (no Shannon expansion: the graph must not read one weight value from two co-present
	// operators).
	// closureNodes (optional) receives, per closure of the result, the graph's slab node it came from.
	NormalForm FlattenStructure(const SlabGraph& graph, const TexelSampler& sampler, std::vector<NodeId>* closureNodes = nullptr);

	// The form without the closures marked in `remove` (each with its parent split, which its sibling takes over; absolute
	// weights are kept). For stand-ins of the empty surface, which storage prunes (normal form N3).
	NormalForm PruneClosures(const NormalForm& form, const std::vector<bool>& remove);

} // namespace slab
