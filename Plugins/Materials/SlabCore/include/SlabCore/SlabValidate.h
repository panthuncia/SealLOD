#pragma once

// Structural validation of a SlabGraph and the diagnostics every SlabCore stage reports through.

#include <cstdint>
#include <string>
#include <vector>

#include "SlabCore/SlabGraph.h"

namespace slab {

	enum class Severity : uint8_t {
		Error = 0,
		Warning = 1,
	};

	enum class DiagnosticCode : uint16_t {
		InvalidRoot = 1,
		InvalidNodeReference,   // a surface child is out of range or not earlier in the node list
		InvalidValueReference,  // a value argument or slab input is out of range or not earlier in the value list
		InvalidTextureReference,
		InvalidSlabReference,
		MissingInput,           // a required input is kInvalidId
		ComponentMismatch,      // arguments or an input have the wrong number of components
		ConstantOutOfRange,     // a constant input lies outside its physical range
		InvalidChannel,
		TooManyNodes,
		UnreachableNode,        // a surface node is not reachable from the root (warning)
		TextureUsageMismatch,   // a normal map bound as color, or the reverse (warning)
		UnsupportedTopology,    // a later stage cannot represent the graph
		UnboundedExpansion,     // expanding shared nodes into contextual instances exceeds the budget
		UnsupportedVisibilityInput, // the coverage that alpha test or blending reads does not fit the visibility slice
		EmptySurface,           // the surface has zero coverage everywhere (warning)
		FallbackTaken,          // no quality tier represents the surface; the material uses its fallback (warning)
	};

	// Where a diagnostic points: a surface node, a value node, a slab or the whole graph.
	enum class DiagnosticSubject : uint8_t {
		Graph = 0,
		SurfaceNode = 1,
		Value = 2,
		Slab = 3,
	};

	struct Diagnostic {
		Severity severity = Severity::Error;
		DiagnosticCode code = DiagnosticCode::InvalidRoot;
		DiagnosticSubject subject = DiagnosticSubject::Graph;
		uint32_t index = kInvalidId;
		std::string message;
	};

	inline constexpr uint32_t kMaxSurfaceNodes = 64;
	inline constexpr uint32_t kMaxValueNodes = 1024;

	struct ValidateOptions {
		// The render path's placement rules: a Fuzz slab only on a Layer's top, a registered kind only on the base. The material
		// language and its normal form have neither rule (docs/material/Materials_Graph_IR.md §9), so the f64 reference turns
		// them off; the renderer's storage still needs them until OP4.
		bool renderPlacement = true;
	};

	// All structural errors and warnings. An empty result, or one with only warnings, means later stages may run.
	std::vector<Diagnostic> Validate(const SlabGraph& graph, const ValidateOptions& options = {});

	bool HasErrors(const std::vector<Diagnostic>& diagnostics);

	// "error InvalidRoot graph: message" lines, prefixed with the graph's source name and identity.
	std::string FormatDiagnostics(const SlabGraph& graph, const std::vector<Diagnostic>& diagnostics);

	const char* DiagnosticCodeName(DiagnosticCode code);

} // namespace slab
