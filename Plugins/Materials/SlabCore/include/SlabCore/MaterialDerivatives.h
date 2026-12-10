#pragma once

// Coordinate derivatives (Materials_Overhaul_Plan.md §4.1 stage 6; Materials_Language_Reference.md §3; docs/material/
// Materials_Compiler.md §8). Two parts:
//
//   1. The plan (AnalyzeDerivatives): compiler data the HLSL backend (OP3) emits. Per canonical node, its derivative rule and
//      whether it carries a dual (its value with its two screen gradients). Only nodes whose gradient some consumer reads carry
//      one: the backward cone of every gradient consumer (a sample's coordinate, splitlr/splittb's coordinate, a custom node's
//      passthrough or provided inputs), cut where a rule passes no gradient (a sample's result, an integer, a piecewise-constant
//      node, a selection's condition, a custom node with rule none). External values at the cut are the seeds.
//   2. The CPU evaluator (EvaluateGradients): values from the f64 reference, gradients by forward mode over the plan, three-point
//      evaluation for rule `finite`. Its per-primitive rule (PrimitiveTangent) is what MaterialDerivativeTests checks against
//      central differences.
//
// The plan works on a root-body graph (the compiler's canonical graph: functions are inlined). A graph with Call nodes is
// analysed through AnalyzeSlices' conservative coordinate flags only (the compiler never needs that).

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"

namespace slab {
	struct SlabTables;
}

namespace slab::mg {

	// A node's derivative rule (language reference §3.3, §3.7).
	enum class GradientRule : uint8_t {
		Zero = 0,	 // no gradient: literals, piecewise-constant nodes, integer and boolean outputs, surfaces
		Analytic,	 // a hand rule (PrimitiveTangent)
		Finite,		 // three-point evaluation: imported functions without a hand rule, pure custom nodes without a stated rule
		Seed,		 // an external value: its gradient comes from the host fetch (barycentric derivatives, the ray cone; §3.2)
		None,		 // outputs carry no gradient: texture samples, custom nodes with rule none
		Passthrough, // a custom node's vector outputs take one input's gradient
		Provided,	 // a custom node returns its outputs' gradients, given its inputs as duals
	};
	const char *GradientRuleName(GradientRule rule);

	// The rule of one primitive or texture definition (no graph needed).
	GradientRule PrimitiveGradientRule(const NodeDef &def);

	// What reads a gradient (§3.1).
	enum class GradientConsumerKind : uint8_t {
		Sample = 0,		// a gradient-filtered texture sample's coordinate (SampleGrad)
		Split,			// splitlr / splittb: the antialiased step's coordinate
		Custom,			// a custom node's passthrough or provided input
		HeightToNormal, // heighttonormal's input: three-point evaluation of the input's whole subgraph, samples included (§3.4)
		Glint,			// a closure's glint_texcoord: the glint lattice's footprint
	};
	const char *GradientConsumerName(GradientConsumerKind kind);

	struct GradientConsumer {
		GradientConsumerKind kind = GradientConsumerKind::Sample;
		NodeId node = kInvalid;
		uint32_t input = kInvalid; // the input index whose gradient it reads
	};

	struct DerivativePlan {
		std::vector<GradientRule> rules; // per canonical node
		std::vector<bool> dual;			 // per canonical node: carries (value, d/dX, d/dY)
		std::vector<GradientConsumer> consumers;
		std::vector<std::string> seeds; // external declarations whose gradient is read, sorted
		uint32_t dualNodes = 0;
		uint32_t finiteNodes = 0;		 // dual nodes evaluated three times (two extra calls each)
		uint32_t threePointSubgraphs = 0; // HeightToNormal consumers
		std::vector<Diagnostic> diagnostics; // an impure node without a rule that carries a dual: an error
		bool Empty() const { return consumers.empty(); }
	};

	// The plan for a root-body graph. link: for custom function providers' purity and rules (may be null).
	DerivativePlan AnalyzeDerivatives(const MaterialGraph &graph, const LinkResult *link = nullptr);

	// --- The CPU evaluator -------------------------------------------------------------------------------------------------

	// A value with its screen gradients. Non-float values have zero gradients.
	struct Dual {
		Value value;
		std::array<Value, 2> gradient; // d/dX, d/dY, each of value's type
	};

	// The forward-mode rule of one primitive (rule Analytic): the output tangents for input tangents (one direction), each
	// tangent of its input's type (non-float inputs: ignored). nullopt and `error` for a definition without a hand rule.
	std::optional<std::vector<Value>> PrimitiveTangent(NodeDefId def, std::span<const Value> inputs, std::span<const Value> tangents,
													   const SampleInputs *sample, std::string &error);

	// Three-point evaluation (rule Finite): f(x + dx) - f(x) per direction, every float input offset by its own gradient.
	std::optional<std::array<std::vector<Value>, 2>> ThreePointGradient(NodeDefId def, std::span<const Value> inputs,
																		 std::span<const std::array<Value, 2>> gradients, const SampleInputs *sample,
																		 std::string &error);

	struct GradientInputs {
		// Seeds by declaration name: the gradients of the host-fetched value (in the declaration's type). Absent: zero.
		std::map<std::string, std::array<Value, 2>, std::less<>> seeds;
		// CPU twins of custom nodes, by node name, else definition name: outputs from inputs (rule finite), and for rule provided
		// the output gradients from the input duals. Absent: zero gradients, with a note.
		std::map<std::string, std::function<std::vector<Value>(std::span<const Value>)>, std::less<>> customFunctions;
		std::map<std::string, std::function<std::vector<std::array<Value, 2>>(std::span<const Dual>)>, std::less<>> customGradients;
	};

	struct GradientEvaluation {
		DerivativePlan plan;
		std::vector<std::vector<Dual>> nodes; // per node, per output (gradients zero where the node carries no dual)
		struct ConsumerValue {
			GradientConsumer consumer;
			Dual coordinate; // what SampleGrad (or the consumer) receives
		};
		std::vector<ConsumerValue> consumers;
		std::vector<Diagnostic> diagnostics;
	};

	// Evaluates a root-body graph's duals at one sample: values from the reference (ReferenceInputs), gradients by the plan.
	GradientEvaluation EvaluateGradients(const MaterialGraph &graph, const LinkResult &link, const ReferenceInputs &inputs, const GradientInputs &gradients,
										 const SlabTables *tables = nullptr);

} // namespace slab::mg
