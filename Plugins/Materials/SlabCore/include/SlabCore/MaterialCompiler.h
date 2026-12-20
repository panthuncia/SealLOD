#pragma once

// The material compiler's front half (Materials_Overhaul_Plan.md §4.1 stages 1-5 and §5.4; docs/material/Materials_Compiler.md,
// the description): validate and link, inline functions, canonicalise (pass-throughs, unbound declarations to their
// defaults, endpoint folding, constant folding, common subexpressions with mask identity kept, commutative operands sorted,
// texture bindings merged), split program from instance (slots per slot class, binding roles, family layouts), identity,
// slices and their requirement sets, the coverage class and the surface's shape; then (OP2 stage 2) coordinate derivatives
// (MaterialDerivatives.h), the budget fit per preset with SurfaceLite and the overlay plans, and the fits' errors. Reports are
// MaterialReport.h; code generation is OP3.
//
// The compiler is renderer-free. It reads the provider registry (MaterialProviders.h) for the link and the kind registry
// (SlabKinds.h) for kind ids; nothing else.

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"

namespace slab {
	struct SlabTables;
}

namespace slab::mg {

	// A coalescing family (Materials_Fit.md §9): a library function and its optional inputs. A graph whose root body calls the
	// function exactly once is in the family. An optional argument is absent when it is a literal equal to its neutral value
	// (a filename: equal string, conventionally empty); an absent argument is static, so the program specialises on it, and an
	// absent texture's samples become the neutral texel. Library functions will declare these themselves (OP9); until then the
	// caller supplies them.
	struct FamilyOptionalInput {
		std::string parameter;
		Value neutral;											// the absent value (a filename: usually "")
		std::array<double, 4> neutralTexel{1.0, 1.0, 1.0, 1.0}; // filename parameters: what an absent texture samples (white)
		// Read by the coverage slice (base colour's alpha, opacity): CompileOptions::familyMaximal leaves it absent in a material that
		// is not opaque, since a placeholder there changes the coverage class (one read is class 1, two are not), so how alpha
		// tests run. Not part of program identity.
		bool coverage = false;
	};
	struct FamilySpec {
		std::string function; // GraphFunction::name (ND_...) or ::node
		uint32_t version = 1;
		std::vector<FamilyOptionalInput> optional;
	};

	struct CompileOptions {
		std::vector<FamilySpec> families;
		// The budget fit (stage 7): the presets (OD5 by default) and the overlay sources' declared shapes (OD19). Both enter
		// program identity.
		std::vector<BudgetPreset> budgets = DefaultBudgetPresets();
		std::vector<OverlayShape> overlays;
		// Measures each fit's error at the compiled instance (CompileResult::fitErrors). Needs the slab tables; null: plans only.
		const SlabTables *tables = nullptr;
		// The sample the errors are measured at. Unset: the default sample (geometric values at their defaults) with every texel
		// 0.5, so texture-driven weights sit inside their range.
		std::optional<ReferenceInputs> fitInputs;
		// Compile the member's largest superset in its coalescing family instead of the member the graph gives (Materials_Fit.md
		// §9; D182): each absent optional input becomes a placeholder binding (its neutral texel; a host binds no texture there,
		// which samples white), except, in a material that is not opaque, inputs the coverage slice reads (FamilyOptionalInput::
		// coverage), so the coverage class is the member's. For an opaque material that is the family's maximal program
		// (`program->hash == program->family.maximal`); a masked or blended one has one per set of its coverage inputs. Its
		// instance holds the member's values, the placeholders neutral. Graphs outside a family compile as usual. Not part of
		// program identity.
		bool familyMaximal = false;
	};

	// One fit's error at an instance (plan §4.1 stage 7): the fitted form against the unfitted one, which the normal form's
	// enumerated-path check makes the reference (Materials_Normal_Form.md: equal below 1e-12 except a covered lobe over a random
	// context). Directional albedo at mu = 1, 0.8, 0.5, 0.25, 0.1, per channel.
	struct FitError {
		std::string preset; // a BudgetPreset's name, or "surfacelite"
		bool measured = false;
		bool exact = false;			  // the plan is empty: nothing to measure
		double albedoError = 0.0;	  // the largest |fitted - reference|
		double albedoGain = 0.0;	  // the largest fitted - reference (energy added)
		double coverageError = 0.0;	  // root coverage: the fit keeps it exactly
		double transmittanceError = 0.0; // occupied transmittance U at normal incidence: kept exactly
	};

	struct CompileResult {
		std::shared_ptr<const Program> program; // null when the graph does not compile (validation errors)
		Instance instance;
		std::vector<Diagnostic> diagnostics; // validation, link, compiler
		bool proxy = false;					 // the material renders as its proxy (link errors: a required value, an unresolved custom node)
		// What the material's compile depends on beyond its program's identity: declarations no provider supplies (a registration
		// under one of these names recompiles the material, which may then reach another program) and the graph functions it
		// inlined (name@version; their bodies are in the canonical structure, so they are not identity themselves).
		std::vector<std::string> unboundNames;
		std::vector<std::string> functions;
		// Per preset, then SurfaceLite (CompileOptions::tables set and the program fitted).
		std::vector<FitError> fitErrors;
		bool Ok() const { return program != nullptr; }
	};

	CompileResult CompileMaterial(const MaterialGraph &graph, const ProviderRegistry &registry, const CompileOptions &options = {});

	// The instance of `graph` in `program`'s layout, when the graph compiles to that program (same hash): a value or texture
	// edit. nullopt, with a diagnostic, when it compiles to a different program (a structural edit, an endpoint crossed, a
	// change in which textures are shared) or does not compile.
	std::optional<Instance> RebuildInstance(const Program &program, const MaterialGraph &graph, const ProviderRegistry &registry,
											const CompileOptions &options = {}, std::vector<Diagnostic> *diagnostics = nullptr);

	// Stage 7 on a compiled program: its fit shape, a plan per preset, SurfaceLite's and the overlay plans. CompileMaterial calls
	// it; it is public so a tool can re-plan for other presets. Diagnostics: a surface the reference cannot lower (no plans).
	void FitProgram(Program &program, const Instance &instance, const ProviderRegistry &registry, const CompileOptions &options,
					std::vector<Diagnostic> &diagnostics);

	// The fits' errors at an instance and a sample (per preset, then "surfacelite"). Empty when the program has no fit shape.
	std::vector<FitError> MeasureFitErrors(const Program &program, const Instance &instance, const ProviderRegistry &registry, const SlabTables &tables,
										   const std::optional<ReferenceInputs> &inputs = std::nullopt);

	// The fit's form of a program at an instance and a sample: the shape with the instance's weights and parameters (what the fit
	// plans apply to). nullopt when the reference cannot lower the surface.
	std::optional<NormalForm> FitForm(const Program &program, const Instance &instance, const ProviderRegistry &registry, const SlabTables *tables,
									  const std::optional<ReferenceInputs> &inputs = std::nullopt, std::vector<Diagnostic> *diagnostics = nullptr);

	// --- The compile-evaluate check (§4.1, T1) ----------------------------------------------------------------------------

	struct EquivalenceOptions {
		double tolerance = 1e-9; // |a - b| <= tolerance * (1 + |b|)
		InstanceValues values = InstanceValues::Exact;
		const SlabTables *tables = nullptr; // the reference's Parameter-mode mixes need them
	};

	struct EquivalenceReport {
		bool equal = true;
		double worst = 0.0;	   // the largest relative difference seen
		uint32_t compared = 0; // scalar quantities compared
		std::string mismatch;  // the first quantity that differs, with both values
	};

	// Evaluates the source graph and the program with its instance data in the f64 reference, with the same inputs, and compares
	// what a consumer sees: coverage, cutoff, occlusion, displacement, blend exports, the surface's response (NormalFormModel at
	// 16 x 16 direction pairs) and its emission, and the proxy flag.
	EquivalenceReport CheckEquivalence(const MaterialGraph &source, const Program &program, const Instance &instance, const ProviderRegistry &registry,
									   const ReferenceInputs &inputs, const EquivalenceOptions &options = {});

} // namespace slab::mg
