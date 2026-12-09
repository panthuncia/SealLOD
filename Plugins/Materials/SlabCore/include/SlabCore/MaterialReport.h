#pragma once

// The per-program report (Materials_Overhaul_Plan.md §4.1 stage 8's metadata, §4.2; docs/material/Materials_Compiler.md §10):
// what a program is and costs, as text for people and as JSON for tools. It is the seed of `slab.report`'s replacement.
//
// Sections: identity (hash, versions), structure (canonical nodes by class, samples, custom nodes, compile statistics), outputs,
// slices (requirement masks and streams, providers, slots, roles, dynamic values), constant layouts per slot class, binding
// roles, the coverage class, the surface's shape, derivatives (consumers, dual nodes, three-point nodes, seeds), the fit per
// preset (plan, counts, record bytes, and with a CompileResult the errors), SurfaceLite, overlay plans, and the family.

#include <string>

#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialProgram.h"

namespace slab::mg {

	// "position|texcoord|gradients" for a requirement mask.
	std::string RequirementNames(uint32_t bits);

	// result (optional): the compile that made the program, for the fits' errors and the diagnostics' counts.
	std::string ProgramReportText(const Program &program, const CompileResult *result = nullptr);
	std::string ProgramReportJson(const Program &program, const CompileResult *result = nullptr);

} // namespace slab::mg
