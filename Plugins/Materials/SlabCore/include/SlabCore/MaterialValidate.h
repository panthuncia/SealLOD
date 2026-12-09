#pragma once

// Validation of a material graph (plan §4.1 stage 1; docs/material/Materials_Graph_IR.md §5): structure, types, spaces,
// uniform inputs, kind schemas, Parameter-mode structure, outputs, external declarations and the custom-node stage and
// derivative rules. Rules that need the provider registry (a Screen-domain value read by coverage, provider types) are the
// link's (MaterialProviders.h). Every diagnostic names its body, node and input.

#include <optional>
#include <string>
#include <vector>

#include "SlabCore/MaterialGraph.h"

namespace slab::mg {

	std::vector<Diagnostic> ValidateGraph(const MaterialGraph& graph);

	// The closure structure of the surface at `port` in body `function` (kInvalid: the root): kinds, static inputs and operator
	// shape, through function calls. Two sides of a Parameter-mode Mix must have equal structures. nullopt when the surface
	// comes from an external value or a custom node (its structure is unknown at compile time) or the graph is malformed.
	std::optional<std::string> SurfaceStructure(const MaterialGraph& graph, uint32_t function, Port port);

} // namespace slab::mg
