// The compiler's budget fit (Materials_Overhaul_Plan.md §4.1 stage 7, §6.4; docs/material/Materials_Compiler.md §9): the
// program's surface as a normal-form shape, a plan per budget preset, SurfaceLite's plan, the overlay plans (OD19), and the
// fits' errors at an instance.

#include "SlabCore/MaterialCompiler.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include "SlabCore/SlabValidate.h"

namespace slab::mg {

	namespace {

		// The default sample for the fit's values: geometric values at the reference's defaults, every texel 0.5.
		ReferenceInputs DefaultFitInputs() {
			ReferenceInputs in;
			in.texels = [](const TextureQuery &) -> std::optional<std::array<double, 4>> { return std::array<double, 4>{0.5, 0.5, 0.5, 0.5}; };
			return in;
		}

		bool IsSurfaceNode(const MaterialGraph &g, NodeId id) {
			const Node &n = g.body.nodes[id];
			if (n.cls == NodeClass::Closure || n.cls == NodeClass::Extension) {
				return true; // an extension node labels the closures it extends (the reference lowers them under its name)
			}
			if (n.cls != NodeClass::External && n.cls != NodeClass::Custom) {
				return false;
			}
			for (uint32_t o = 0; o < n.outputCount; ++o) {
				if (g.body.outputTypes[n.firstOutput + o].base == BaseType::Surface) {
					return true;
				}
			}
			return false;
		}

		std::string ClosureLabel(NodeId id) { return "c" + std::to_string(id); }

		// "c<id>" (a Parameter-mode merge's "c<a>|c<b>" names its first side) as the canonical node id, or kInvalid.
		NodeId ParseLabel(const std::string &label) {
			if (label.size() < 2 || label[0] != 'c') {
				return kInvalid;
			}
			const size_t end = label.find('|');
			const std::string digits = label.substr(1, end == std::string::npos ? std::string::npos : end - 1);
			if (digits.empty() || !std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) {
				return kInvalid;
			}
			return static_cast<NodeId>(std::stoul(digits));
		}

		uint32_t RecordAfter(const Program &p, const FitPlan &plan) {
			if (plan.ops.empty()) {
				return std::max(plan.after.recordBytes, p.surface.maySimple ? 0u : (plan.after.closures == 1 ? 20u : 0u));
			}
			// A fitted single Slab has a free F90 (a merge's): not the simple pixel.
			return plan.after.recordBytes == 0 && plan.after.closures == 1 ? 20u : plan.after.recordBytes;
		}

		void Note(std::vector<Diagnostic> *diagnostics, Severity severity, std::string message) {
			if (!diagnostics) {
				return;
			}
			Diagnostic d;
			d.severity = severity;
			d.code = DiagnosticCode::NotImplemented;
			d.message = std::move(message);
			diagnostics->push_back(std::move(d));
		}

	} // namespace

	std::optional<NormalForm> FitForm(const Program &program, const Instance &instance, const ProviderRegistry &registry, const SlabTables *tables,
									  const std::optional<ReferenceInputs> &inputs, std::vector<Diagnostic> *diagnostics) {
		if (!program.canonical.outputs.surface.Valid()) {
			return std::nullopt;
		}
		Instance own = instance;
		own.program = program.hash;
		MaterialGraph g = InstantiateProgram(program, own);
		// Unique names, so each lowered closure names its canonical node.
		for (NodeId id = 0; id < g.body.nodes.size(); ++id) {
			if (IsSurfaceNode(g, id)) {
				g.body.nodes[id].name = ClosureLabel(id);
			}
		}
		const LinkResult link = Link(g, registry);
		ReferenceInputs in = inputs ? *inputs : DefaultFitInputs();
		for (const ExternalDecl &decl : g.externals) {
			if (decl.type.base == BaseType::Surface && !in.fieldSurfaces.contains(decl.name)) {
				in.fieldSurfaces[decl.name] = SlabParameters{}; // a field surface is one Slab closure (its shape is what matters)
			}
		}
		MaterialReference reference(g, link, std::move(in), tables);
		const ReferenceMaterial m = reference.EvaluateMaterial();
		slab::ValidateOptions validate;
		validate.renderPlacement = false;
		if (m.lowered.nodes.empty() || slab::HasErrors(slab::Validate(m.lowered, validate))) {
			Note(diagnostics, Severity::Warning, "the budget fit: the surface does not lower to the normal form, so the program has no fit plans");
			return std::nullopt;
		}
		const TexelSampler none = [](const SlabGraph &, const slab::ValueNode &) { return std::array<double, 4>{}; };
		std::vector<slab::NodeId> sources;
		NormalForm form = FlattenStructure(m.lowered, none, &sources);

		// Annotations: the normal each closure uses (canonical ports: one port, one basis) and its extensions (the glint first).
		const MaterialGraph &cg = program.canonical;
		std::map<std::pair<uint64_t, uint64_t>, uint32_t> bases;
		std::vector<bool> remove(form.closures.size(), false);
		for (size_t i = 0; i < form.closures.size(); ++i) {
			NormalFormClosure &c = form.closures[i];
			const std::string &label = m.lowered.nodes[sources[i]].sourceLabel;
			if (label == "empty") {
				remove[i] = true; // the reference's stand-in for the empty surface: storage prunes it (N3)
				continue;
			}
			NodeId id = ParseLabel(label);
			// An extension node's label: the chain of extension nodes down to its closure (the canonical graph has them only over
			// leaves), inner first.
			std::vector<ExtensionKind> applied;
			while (id < cg.body.nodes.size() && cg.body.nodes[id].cls == NodeClass::Extension) {
				applied.insert(applied.begin(), GetExtensionSchema(cg.body.nodes[id].def).kind);
				const std::span<const Input> x = cg.InputsOf(cg.body, id);
				id = !x.empty() && x[0].source == InputSource::Connection ? x[0].port.node : kInvalid;
			}
			bool glint = false;
			std::pair<uint64_t, uint64_t> key{0xFFFF0000ull + i, 0}; // unknown: its own normal
			if (id < cg.body.nodes.size() && cg.body.nodes[id].cls == NodeClass::Closure) {
				const KindSchema &schema = GetKindSchema(cg.body.nodes[id].def);
				const std::span<const Input> x = cg.InputsOf(cg.body, id);
				for (uint32_t k = 0; k < schema.inputs.size() && k < x.size(); ++k) {
					const KindSchemaInput &si = schema.inputs[k];
					if (si.role == KindInputRole::Glint && x[k].source == InputSource::Literal && cg.literals[x[k].literal].b) {
						glint = true;
					}
					if (si.role == KindInputRole::Normal) {
						key = x[k].source == InputSource::Connection ? std::make_pair(uint64_t(x[k].port.node), uint64_t(x[k].port.output))
																	 : std::make_pair(uint64_t(0xFFFFFFFFull) + x[k].literal, uint64_t(1));
					}
				}
			} else if (id < cg.body.nodes.size()) {
				key = {0xFFFF0000ull + id, 2}; // a field or custom surface: its own normal
				const Node &n = cg.body.nodes[id];
				if (n.cls == NodeClass::Custom && n.def < cg.customDefs.size()) {
					glint = cg.customDefs[n.def].surface.Glints() > 0; // the declared shape's glint (OP7.2)
				}
			}
			c.extensions = ClosureExtensions(c.parameters.kind, glint, applied);
			const auto [it, inserted] = bases.emplace(key, static_cast<uint32_t>(bases.size()));
			c.basis = it->second;
			(void)inserted;
		}
		if (std::find(remove.begin(), remove.end(), true) != remove.end()) {
			form = PruneClosures(form, remove);
		}
		return form;
	}

	void FitProgram(Program &program, const Instance &instance, const ProviderRegistry &registry, const CompileOptions &options,
					std::vector<Diagnostic> &diagnostics) {
		program.fitted = false;
		program.fitShape = {};
		program.fits.clear();
		program.surfaceLite = {};
		program.overlayFits.clear();
		std::optional<NormalForm> form;
		try {
			form = FitForm(program, instance, registry, options.tables, options.fitInputs, &diagnostics);
		} catch (const std::exception &e) {
			Note(&diagnostics, Severity::Warning, std::string("the budget fit failed: ") + e.what());
		}
		if (!form) {
			return;
		}
		program.fitShape = std::move(*form);
		program.fitted = true;
		for (const BudgetPreset &preset : options.budgets) {
			ProgramFit f;
			f.preset = preset.name;
			f.budget = preset.budget;
			f.plan = PlanFit(program.fitShape, preset.budget);
			f.recordBytes = RecordAfter(program, f.plan);
			program.fits.push_back(std::move(f));
		}
		program.surfaceLite.preset = "surfacelite";
		program.surfaceLite.budget = kSurfaceLiteBudget;
		program.surfaceLite.plan = PlanFit(program.fitShape, kSurfaceLiteBudget);
		program.surfaceLite.recordBytes = RecordAfter(program, program.surfaceLite.plan);
		for (const OverlayShape &overlay : options.overlays) {
			for (const BudgetPreset &preset : options.budgets) {
				ProgramOverlayFit o;
				o.source = overlay.name;
				o.preset = preset.name;
				o.op = overlay.op;
				o.plan = PlanOverlayFit(program.fitShape, overlay.shape, overlay.op, preset.budget);
				program.overlayFits.push_back(std::move(o));
			}
		}
	}

	std::vector<FitError> MeasureFitErrors(const Program &program, const Instance &instance, const ProviderRegistry &registry, const SlabTables &tables,
										   const std::optional<ReferenceInputs> &inputs) {
		std::vector<FitError> out;
		if (!program.fitted) {
			return out;
		}
		const std::optional<NormalForm> form = FitForm(program, instance, registry, &tables, inputs);
		if (!form || form->closures.size() != program.fitShape.closures.size() || form->splits.size() != program.fitShape.splits.size()) {
			return out; // another shape at these values: the program's plans do not apply (cannot happen for a valid instance)
		}
		const NormalFormModel reference(*form);
		constexpr double kMus[] = {1.0, 0.8, 0.5, 0.25, 0.1};
		constexpr uint32_t kGrid = 32;
		std::vector<Vec3> referenceAlbedo;
		for (double mu : kMus) {
			referenceAlbedo.push_back(reference.DirectionalAlbedo({std::sqrt(1.0 - mu * mu), 0.0, mu}, kGrid));
		}
		const CoverageStatistics referenceStatistics = NormalFormStatistics(*form);
		std::vector<const ProgramFit *> fits;
		for (const ProgramFit &f : program.fits) {
			fits.push_back(&f);
		}
		fits.push_back(&program.surfaceLite);
		for (const ProgramFit *f : fits) {
			FitError e;
			e.preset = f->preset;
			e.measured = true;
			if (f->plan.ops.empty()) {
				e.exact = true;
				out.push_back(e);
				continue;
			}
			const NormalForm fitted = ApplyFitPlan(tables, *form, f->plan);
			const NormalFormModel model(fitted);
			for (size_t k = 0; k < std::size(kMus); ++k) {
				const double mu = kMus[k];
				const Vec3 a = model.DirectionalAlbedo({std::sqrt(1.0 - mu * mu), 0.0, mu}, kGrid);
				for (int c = 0; c < 3; ++c) {
					e.albedoError = std::max(e.albedoError, std::abs(a[c] - referenceAlbedo[k][c]));
					e.albedoGain = std::max(e.albedoGain, a[c] - referenceAlbedo[k][c]);
				}
			}
			const CoverageStatistics s = NormalFormStatistics(fitted);
			e.coverageError = std::abs(s.coverage - referenceStatistics.coverage);
			for (int c = 0; c < 3; ++c) {
				e.transmittanceError = std::max(e.transmittanceError, std::abs(s.occupied[c] - referenceStatistics.occupied[c]));
			}
			out.push_back(e);
		}
		return out;
	}

} // namespace slab::mg
