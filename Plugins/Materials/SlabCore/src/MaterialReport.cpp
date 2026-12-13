// The per-program report (MaterialReport.h). One tree, two renderings: indented text and JSON.

#include "SlabCore/MaterialReport.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <sstream>

#include "SlabCore/SlabRecord.h"

namespace slab::mg {

	namespace {

		struct R {
			enum class Kind : uint8_t { Object, Array, String, Number, Integer, Bool } kind = Kind::Object;
			std::string key;
			std::string s;
			double d = 0.0;
			int64_t i = 0;
			bool b = false;
			std::vector<R> items;

			static R Obj(std::string key = {}) { return {Kind::Object, std::move(key)}; }
			static R Arr(std::string key = {}) { return {Kind::Array, std::move(key)}; }
			R &Add(R r) {
				items.push_back(std::move(r));
				return items.back();
			}
			R &Str(std::string key, std::string v) { return Add({Kind::String, std::move(key), std::move(v)}); }
			R &Num(std::string key, double v) {
				R r{Kind::Number, std::move(key)};
				r.d = v;
				return Add(std::move(r));
			}
			R &Int(std::string key, int64_t v) {
				R r{Kind::Integer, std::move(key)};
				r.i = v;
				return Add(std::move(r));
			}
			R &Bool(std::string key, bool v) {
				R r{Kind::Bool, std::move(key)};
				r.b = v;
				return Add(std::move(r));
			}
			R &Child(std::string key) { return Add(Obj(std::move(key))); }
			R &List(std::string key) { return Add(Arr(std::move(key))); }
			bool Scalar() const { return kind != Kind::Object && kind != Kind::Array; }
		};

		std::string Number(double v) {
			if (!std::isfinite(v)) {
				return "null";
			}
			char buffer[32];
			std::snprintf(buffer, sizeof buffer, "%.6g", v);
			return buffer;
		}

		std::string Escape(const std::string &s) {
			std::string out;
			for (char c : s) {
				switch (c) {
				case '"': out += "\\\""; break;
				case '\\': out += "\\\\"; break;
				case '\n': out += "\\n"; break;
				case '\t': out += "\\t"; break;
				default:
					if (static_cast<unsigned char>(c) < 0x20) {
						char buffer[8];
						std::snprintf(buffer, sizeof buffer, "\\u%04x", c);
						out += buffer;
					} else {
						out += c;
					}
				}
			}
			return out;
		}

		std::string ScalarText(const R &r, bool json) {
			switch (r.kind) {
			case R::Kind::String: return json ? "\"" + Escape(r.s) + "\"" : r.s;
			case R::Kind::Number: return Number(r.d);
			case R::Kind::Integer: return std::to_string(r.i);
			case R::Kind::Bool: return r.b ? "true" : "false";
			default: return {};
			}
		}

		void Json(const R &r, std::ostringstream &out, int depth) {
			const std::string pad(static_cast<size_t>(depth) * 2, ' ');
			if (r.Scalar()) {
				out << ScalarText(r, true);
				return;
			}
			const bool object = r.kind == R::Kind::Object;
			if (r.items.empty()) {
				out << (object ? "{}" : "[]");
				return;
			}
			const bool inlineArray = !object && std::all_of(r.items.begin(), r.items.end(), [](const R &x) { return x.Scalar(); });
			out << (object ? "{" : "[");
			for (size_t k = 0; k < r.items.size(); ++k) {
				const R &x = r.items[k];
				if (!inlineArray) {
					out << "\n" << pad << "  ";
				} else if (k > 0) {
					out << " ";
				}
				if (object) {
					out << "\"" << Escape(x.key) << "\": ";
				}
				Json(x, out, depth + 1);
				if (k + 1 < r.items.size()) {
					out << ",";
				}
			}
			if (!inlineArray) {
				out << "\n" << pad;
			}
			out << (object ? "}" : "]");
		}

		void Text(const R &r, std::ostringstream &out, int depth) {
			const std::string pad(static_cast<size_t>(depth) * 2, ' ');
			for (size_t k = 0; k < r.items.size(); ++k) {
				const R &x = r.items[k];
				const std::string label = r.kind == R::Kind::Array ? "- " : x.key + ": ";
				if (x.Scalar()) {
					out << pad << label << ScalarText(x, false) << "\n";
				} else if (x.kind == R::Kind::Array && std::all_of(x.items.begin(), x.items.end(), [](const R &y) { return y.Scalar(); })) {
					out << pad << label;
					for (size_t j = 0; j < x.items.size(); ++j) {
						out << (j ? ", " : "") << ScalarText(x.items[j], false);
					}
					out << (x.items.empty() ? "none" : "") << "\n";
				} else if (depth > 0 && x.kind == R::Kind::Object && !x.items.empty() && x.items.size() <= 6 &&
						   std::all_of(x.items.begin(), x.items.end(), [](const R &y) { return y.Scalar(); })) {
					// A small object of scalars only (a slot, a role, a consumer, a budget, counts, an error): one line.
					out << pad << label;
					for (size_t j = 0; j < x.items.size(); ++j) {
						out << (j ? ", " : "") << x.items[j].key << " " << ScalarText(x.items[j], false);
					}
					out << "\n";
				} else if (r.kind == R::Kind::Array && x.kind == R::Kind::Object && !x.items.empty() && x.items.front().Scalar()) {
					// A list item: its first field on the dash line.
					out << pad << "- " << x.items.front().key << ": " << ScalarText(x.items.front(), false) << "\n";
					R rest = x;
					rest.items.erase(rest.items.begin());
					Text(rest, out, depth + 1);
				} else {
					out << pad << (r.kind == R::Kind::Array ? "-" : x.key + ":") << "\n";
					Text(x, out, depth + 1);
				}
			}
		}

		const char *Hex(uint32_t v, char (&buffer)[16]) {
			std::snprintf(buffer, sizeof buffer, "0x%x", v);
			return buffer;
		}

		void Budget(R &r, const FitBudget &b) {
			r.Int("closures", b.closures);
			r.Int("covers", b.covers);
			r.Int("recordBytes", b.recordBytes);
		}

		void Counts(R &r, const char *key, const FitCounts &c) {
			R &x = r.Child(key);
			x.Int("closures", c.closures);
			x.Int("covers", c.covers);
			x.Int("recordBytes", c.recordBytes);
		}

		void Plan(R &r, const FitPlan &plan) {
			r.Str("plan", plan.Describe());
			R &ops = r.List("ops");
			for (const FitOp &op : plan.ops) {
				R &o = ops.Add(R::Obj());
				o.Str("kind", FitOpKindName(op.kind));
				o.Int("first", op.first);
				if (op.kind == FitOpKind::Merge || op.kind == FitOpKind::Sink) {
					o.Int("second", op.second);
				}
				o.Int("costClass", op.cost);
			}
			Counts(r, "before", plan.before);
			Counts(r, "after", plan.after);
			r.Bool("withinBudget", plan.withinBudget);
		}

		void Error(R &r, const CompileResult *result, const std::string &preset) {
			if (!result) {
				return;
			}
			for (const FitError &e : result->fitErrors) {
				if (e.preset != preset || !e.measured) {
					continue;
				}
				R &x = r.Child("error");
				x.Bool("exact", e.exact);
				x.Num("albedo", e.albedoError);
				x.Num("albedoGain", e.albedoGain);
				x.Num("coverage", e.coverageError);
				x.Num("transmittance", e.transmittanceError);
			}
		}

		R Build(const Program &p, const CompileResult *result) {
			R root = R::Obj();
			char hex[16];
			{
				R &id = root.Child("program");
				id.Str("hash", p.hash.Hex());
				id.Str("name", p.canonical.name);
				id.Int("compilerVersion", kMaterialCompilerVersion);
				id.Int("constantLayoutVersion", kConstantLayoutVersion);
				id.Int("recordLayoutVersion", kRecordLayoutVersion);
			}
			{
				R &st = root.Child("structure");
				std::map<std::string, int64_t> byClass;
				uint32_t samples = 0, custom = 0, external = 0;
				for (const Node &n : p.canonical.body.nodes) {
					byClass[NodeClassName(n.cls)]++;
					if (n.cls == NodeClass::Value && GetNodeDef(n.def).cls == NodeDefClass::Texture) {
						++samples;
					}
					custom += n.cls == NodeClass::Custom ? 1u : 0u;
					external += n.cls == NodeClass::External ? 1u : 0u;
				}
				st.Int("canonicalNodes", p.statistics.canonicalNodes);
				R &classes = st.Child("nodesByClass");
				for (const auto &[name, count] : byClass) {
					classes.Int(name, count);
				}
				st.Int("samples", samples);
				st.Int("customNodes", custom);
				st.Int("externalValues", external);
				st.Int("sourceNodes", p.statistics.sourceNodes);
				st.Int("inlinedCalls", p.statistics.inlinedCalls);
				st.Int("folded", p.statistics.folded);
				st.Int("endpoints", p.statistics.endpoints);
				st.Int("merged", p.statistics.merged);
			}
			{
				R &o = root.Child("outputs");
				const MaterialOutputs &out = p.canonical.outputs;
				o.Str("alphaMode", AlphaModeName(p.alphaMode));
				o.Bool("twoSided", p.twoSided);
				o.Bool("coverage", out.coverage.Valid());
				o.Bool("displacement", out.displacement.Valid());
				o.Bool("occlusion", out.occlusion.Valid());
				R &blend = o.List("blend");
				for (const BlendExport &b : out.blend) {
					blend.Str({}, "blend." + b.name);
				}
			}
			{
				R &slices = root.List("slices");
				for (const ProgramSlice &s : p.slices) {
					R &x = slices.Add(R::Obj());
					x.Str("name", s.name);
					x.Bool("present", s.present);
					if (!s.present) {
						continue;
					}
					x.Str("requirementMask", Hex(s.requirements.bits, hex));
					x.Str("requirements", RequirementNames(s.requirements.bits));
					R &streams = x.List("streams");
					for (const std::string &v : s.requirements.streams) {
						streams.Str({}, v);
					}
					R &providers = x.List("providers");
					for (const std::string &v : s.providers) {
						providers.Str({}, v);
					}
					x.Int("nodes", s.nodes);
					x.Int("samples", s.samples);
					x.Int("slots", static_cast<int64_t>(s.slots.size()));
					x.Int("roles", static_cast<int64_t>(s.roles.size()));
					R &dynamic = x.List("dynamicValues");
					for (const std::string &v : s.dynamicValues) {
						dynamic.Str({}, v);
					}
				}
			}
			{
				R &layouts = root.List("layouts");
				for (uint32_t c = 0; c < kConstantClassCount; ++c) {
					const ConstantLayout &l = p.layouts[c];
					R &x = layouts.Add(R::Obj());
					x.Str("class", ConstantClassName(static_cast<ConstantClass>(c)));
					x.Int("bytes", l.size);
					R &slots = x.List("slots");
					for (const ConstantSlot &s : l.slots) {
						R &y = slots.Add(R::Obj());
						y.Str("name", s.name);
						y.Str("type", TypeName(s.type));
						y.Int("offset", s.offset);
						y.Int("size", s.size);
						y.Str("slices", Hex(s.slices, hex));
					}
				}
			}
			{
				R &roles = root.List("roles");
				for (size_t r = 0; r < p.roles.size(); ++r) {
					R &x = roles.Add(R::Obj());
					x.Int("index", static_cast<int64_t>(r));
					x.Str("type", TypeName(p.roles[r].type));
					x.Str("slices", Hex(p.roles[r].slices, hex));
					x.Int("uses", static_cast<int64_t>(p.roles[r].uses.size()));
					if (p.roles[r].familyRole != kInvalid) {
						x.Int("familyRole", p.roles[r].familyRole);
					}
				}
			}
			{
				R &c = root.Child("coverage");
				c.Int("class", static_cast<int64_t>(p.coverage.cls));
				c.Str("className", CoverageClassName(p.coverage.cls));
				c.Str("reason", p.coverage.reason);
				if (p.coverage.cls == CoverageClass::Canonical) {
					c.Int("role", p.coverage.role == kInvalid ? -1 : static_cast<int64_t>(p.coverage.role));
					c.Int("channel", p.coverage.channel);
					c.Int("uvSet", p.coverage.uvSet);
					c.Bool("transformed", p.coverage.transformed);
					c.Bool("factor", p.coverage.factor);
				}
			}
			{
				R &s = root.Child("surface");
				const SurfaceShape &sh = p.surface;
				s.Int("closures", sh.closures);
				s.Int("covers", sh.covers);
				s.Int("layers", sh.layers);
				s.Int("mixes", sh.mixes);
				s.Int("fieldSurfaces", sh.fieldSurfaces);
				s.Int("customSurfaces", sh.customSurfaces);
				s.Int("glints", sh.glints);
				s.Int("extraBases", sh.extraBases);
				s.Str("kinds", Hex(sh.kinds, hex));
				s.Int("recordBytes", sh.recordBytes);
				s.Bool("maySimple", sh.maySimple);
				s.Bool("exceedsRecord", sh.exceedsRecord);
			}
			{
				R &d = root.Child("derivatives");
				const DerivativePlan &dp = p.derivatives;
				d.Int("consumers", static_cast<int64_t>(dp.consumers.size()));
				d.Int("dualNodes", dp.dualNodes);
				d.Int("threePointNodes", dp.finiteNodes);
				d.Int("threePointSubgraphs", dp.threePointSubgraphs);
				R &seeds = d.List("seeds");
				for (const std::string &v : dp.seeds) {
					seeds.Str({}, v);
				}
				std::map<std::string, int64_t> rules;
				for (size_t n = 0; n < dp.rules.size(); ++n) {
					if (dp.dual[n]) {
						rules[GradientRuleName(dp.rules[n])]++;
					}
				}
				R &byRule = d.Child("dualNodesByRule");
				for (const auto &[name, count] : rules) {
					byRule.Int(name, count);
				}
				R &list = d.List("consumerList");
				for (const GradientConsumer &c : dp.consumers) {
					R &x = list.Add(R::Obj());
					x.Str("kind", GradientConsumerName(c.kind));
					x.Int("node", c.node);
					x.Int("input", c.input);
				}
			}
			{
				R &fit = root.Child("fit");
				fit.Bool("fitted", p.fitted);
				if (p.fitted) {
					fit.Int("shapeClosures", static_cast<int64_t>(p.fitShape.closures.size()));
					fit.Int("shapeSplits", static_cast<int64_t>(p.fitShape.splits.size()));
				}
				R &presets = fit.List("presets");
				std::vector<const ProgramFit *> all;
				for (const ProgramFit &f : p.fits) {
					all.push_back(&f);
				}
				if (p.fitted) {
					all.push_back(&p.surfaceLite);
				}
				for (const ProgramFit *f : all) {
					R &x = presets.Add(R::Obj());
					x.Str("preset", f->preset);
					Budget(x.Child("budget"), f->budget);
					Plan(x, f->plan);
					x.Int("recordBytes", f->recordBytes);
					Error(x, result, f->preset);
				}
				R &overlays = fit.List("overlays");
				for (const ProgramOverlayFit &o : p.overlayFits) {
					R &x = overlays.Add(R::Obj());
					x.Str("source", o.source);
					x.Str("preset", o.preset);
					x.Str("operator", o.op == OverlayOperator::MixOver ? "MixOver" : "LayerOver");
					Plan(x, o.plan);
					x.Bool("endpointExact", o.plan.endpointExact);
				}
			}
			{
				R &f = root.Child("family");
				f.Bool("valid", p.family.valid);
				if (p.family.valid) {
					f.Str("function", p.family.function);
					f.Int("version", p.family.version);
					f.Str("id", Hex(static_cast<uint32_t>(p.family.id), hex));
					f.Str("presentMask", Hex(p.family.presentMask, hex));
					R &opt = f.List("optionalInputs");
					for (const std::string &v : p.family.optionalInputs) {
						opt.Str({}, v);
					}
					f.Str("maximal", p.family.maximal.Hex());
					f.Int("blockSize", p.family.blockSize);
					f.Int("roleCount", p.family.roleCount);
				}
			}
			if (result) {
				R &d = root.Child("diagnostics");
				int64_t counts[3] = {0, 0, 0};
				for (const Diagnostic &x : result->diagnostics) {
					counts[static_cast<int>(x.severity)]++;
				}
				d.Int("errors", counts[2]);
				d.Int("warnings", counts[1]);
				d.Int("notes", counts[0]);
				d.Bool("proxy", result->proxy);
				R &unbound = d.List("unboundNames");
				for (const std::string &v : result->unboundNames) {
					unbound.Str({}, v);
				}
			}
			return root;
		}

	} // namespace

	std::string RequirementNames(uint32_t bits) {
		static const char *names[] = {"position", "normal", "tangent", "texcoord", "color", "view", "view_tangent", "time", "instance", "screen", "gradients"};
		std::string out;
		for (uint32_t k = 0; k < std::size(names); ++k) {
			if (bits & (1u << k)) {
				out += (out.empty() ? "" : "|") + std::string(names[k]);
			}
		}
		return out.empty() ? "none" : out;
	}

	std::string ProgramReportText(const Program &program, const CompileResult *result) {
		std::ostringstream out;
		Text(Build(program, result), out, 0);
		return out.str();
	}

	std::string ProgramReportJson(const Program &program, const CompileResult *result) {
		std::ostringstream out;
		Json(Build(program, result), out, 0);
		out << "\n";
		return out.str();
	}

} // namespace slab::mg
