#pragma once

// Footprint feedback metadata (docs/material/Materials_Cutover.md stage 3e; Materials_Codegen.md §6.5). A program's evaluation
// reports one footprint per coordinate base: the finest log2 of the base's screen footprint over the pixels it evaluated, written
// once per base by the kernel (materialFootprint.hlsli). This file is the CPU half: which bases a program has, and for each
// binding role the base it samples against and the log2 offset from the base's footprint to the role's.
//
// A base is a declaration the host seeds with screen gradients and that a sample coordinate is an affine function of:
//   - a UV set (a vector2 texcoord declaration: uvN, or a bound alias such as USD's `st`): footprint log2 max(|dUV/dx|, |dUV/dy|)
//   - a position (Pworld, Pobject, Pmodel): the finest of its three axis planes' footprints, so a planar or triplanar
//     projection of it is never asked for coarser than it is sampled
// A role's offset is log2 of the coordinate's largest stretch of its base (the operator norm of the Jacobian): the texture's
// footprint is at most base + offset, so the client asks for the role's texture at that footprint.
//
// What carries no gradient adds none: literals, material constants, per-frame and per-instance values, time, sample results
// (a dependent read reports against the base its coordinate derives from), piecewise-constant nodes, custom nodes with rule
// none, and seeds that are not bases (normals, vertex colour: the host gives them no gradient). A custom node with rule
// passthrough follows its derivative input. Anything else on a coordinate's path to a base (a nonlinear function of it, a
// finite or provided gradient, two bases) leaves the role without a base, with the reason. Nothing reports per sample.
//
// Offsets read the instance's values (InstantiateProgram): FeedbackOffsets. A role whose offset reads only static values has
// it in the plan already (offsetStatic). An offset that reads per-frame or per-instance values, or a value the analysis does
// not evaluate, is unknown: the client takes 0 and the reason says why.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProviders.h"

namespace slab::mg {

	struct Program;
	struct Instance;

	// Bumped when the analysis or the kernel's footprint changes (part of the generated file: kHlslGeneratorVersion follows it).
	inline constexpr uint32_t kFeedbackVersion = 1;
	// The most bases a program reports (the footprint buffer's stride per instance row, materialFootprint.hlsli).
	inline constexpr uint32_t kFeedbackMaxBases = 4;

	struct FeedbackBase {
		std::string declaration; // the external declaration the host seeds
		uint32_t components = 2; // 2: a UV set; 3: a position (the finest axis plane)
	};

	struct RoleFeedback {
		uint32_t base = kInvalid;	 // index into FeedbackPlan::bases; kInvalid: none (reason)
		bool offsetKnown = false;	 // false: the client takes 0 (reason)
		bool offsetStatic = false;	 // the offset reads no material constant: log2Offset holds it for every instance
		double log2Offset = 0.0;	 // offsetStatic: the offset; otherwise FeedbackOffsets
		std::string reason;			 // why there is no base, or why the offset is unknown
	};

	struct FeedbackPlan {
		std::vector<FeedbackBase> bases; // in first-use order; at most kFeedbackMaxBases (further bases: their roles have none)
		std::vector<RoleFeedback> roles; // per binding role (Program::roles)
	};

	// The plan of a compiled program. link: the program's link (externals' providers: which carry no gradient, texcoord aliases).
	FeedbackPlan AnalyzeFeedback(const Program &program, const LinkResult &link);

	// Per role, the log2 offset for one instance of the plan's program (0 where the plan has no base or the offset is unknown).
	std::vector<float> FeedbackOffsets(const Program &program, const Instance &instance, const FeedbackPlan &plan);

	// The encoding of a footprint word (materialFootprint.hlsli): (log2 + 32) * 256 as an integer, at least 1; 0xFFFFFFFF none.
	inline constexpr float kFootprintOffset = 32.0f;
	inline constexpr float kFootprintScale = 256.0f;
	inline constexpr uint32_t kFootprintNone = 0xFFFFFFFFu;
	inline float DecodeFootprint(uint32_t word) { return static_cast<float>(word) / kFootprintScale - kFootprintOffset; }

} // namespace slab::mg
