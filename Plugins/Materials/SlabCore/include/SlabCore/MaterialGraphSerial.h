#pragma once

// A material graph as bytes (Materials_Overhaul_Plan.md §11.5 OP9.7): the source a program compiles from, stored by the
// materials module's program-set archive so that an offline compile can compile the program again (a generator or compiler
// change recompiles it; the content that made the graph is not needed). Compiling the read graph with the same options and
// providers gives the same program as compiling the written one.
//
// Definitions are written by name, not by id: a value, external or operator node's definition by its node definition name
// (ND_...), a closure node's by its kind schema's node, an extension node's by its extension schema's node. Reading resolves
// them in this process's tables and registries, so a graph written before a kind registered in another order reads the same.
// A name this process does not know fails the read. Function, custom node and parameter indices are the graph's own.
//
// The format is versioned (kMaterialGraphSerialVersion): another version fails the read, never misreads.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "SlabCore/MaterialGraph.h"

namespace slab::mg {

	// 1: OP9.7.
	inline constexpr uint32_t kMaterialGraphSerialVersion = 1;

	std::string SerializeMaterialGraph(const MaterialGraph& graph);
	// nullopt with `error` set when the bytes are not a graph of this version, or name a definition this process lacks.
	std::optional<MaterialGraph> DeserializeMaterialGraph(std::string_view bytes, std::string& error);

} // namespace slab::mg
