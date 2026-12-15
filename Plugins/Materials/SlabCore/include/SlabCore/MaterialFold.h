#pragma once

#include "SlabCore/MaterialGraph.h"

namespace slab::mg {

	// Fold expansion (OP9.3; MaterialGraph.h "Folds"). A fold unrolled: max calls of its body, element i reading index i, each
	// masked by i < count, combined by value nodes (sum, argmax) or by a chain of mixes (parameter, exact):
	//   acc = element 0 (parameter) or the empty surface (exact); C = the coefficients so far
	//   per element: C += c_i; acc = mix(acc, element_i, c_i / C)
	//   then acc = mix(acc, default, fill), or (a parameter fold without a default) weight(acc, min(1, W))
	// An Exact fold's chain is its definition; the compiler unrolls it before anything else. The others' chains are what the
	// loop computes, written out: the tests' unrolled reference (a parameter fold's loop is this chain of pairwise parameter
	// merges, materialFold.hlsli).
	enum class FoldExpansion : uint8_t {
		Exact = 0, // only Exact folds (the compiler)
		All = 1,   // every fold (the unrolled reference)
	};

	bool HasFolds(const MaterialGraph& graph);
	// The graph with its folds of `which` unrolled. Externals, functions and custom definitions keep their indices; node ids
	// change in the bodies that held folds (outputs are remapped).
	MaterialGraph ExpandFolds(const MaterialGraph& graph, FoldExpansion which);

} // namespace slab::mg
