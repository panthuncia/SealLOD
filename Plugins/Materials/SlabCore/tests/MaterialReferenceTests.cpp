// The material reference interpreter's tests (Materials_Overhaul_Plan.md §17, OP1; docs/material/Materials_Graph_IR.md §7):
// value-node semantics with the numeric edge cases of Materials_Language_Reference.md §2.3, every primitive evaluated,
// noise sanity, graph evaluation (image samples, external values, functions, transforms), the operator tests of
// SlabComposeTests ported to the IR and checked against the normal form, Parameter-mode mixes, the closure boundary, a
// registered kind, and the fixtures' surfaces. CPU only; links the baked slab tables for the fit's merge.
//
// Golden values against MaterialX's own renderer are not here (OP3, with WARP): they plug in as a table of (fixture node,
// sample, expected value) rows checked by EvaluateValueNode and MaterialReference::Evaluate, beside TestNumericEdges.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
#include "SlabCore/MaterialValidate.h"
#include "SlabCore/SlabCompose.h"
#include "SlabCore/SlabFit.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabNormalForm.h"
#include "SlabCore/SlabTables.h"

using namespace slab;
using namespace slab::mg;
using mg::ColorSpace;
using mg::Diagnostic;
using mg::DiagnosticCode;
using mg::NodeId;
using mg::Severity;
using mg::Value;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	std::string Fmt(const char* format, double a, double b = 0.0, double c = 0.0) {
		char buffer[256];
		std::snprintf(buffer, sizeof(buffer), format, a, b, c);
		return buffer;
	}

	using B = MaterialGraphBuilder;

	const TexelSampler kNoTextures = [](const SlabGraph&, const slab::ValueNode&) { return std::array<double, 4>{}; };

	double MaxRelative(Vec3 a, Vec3 b) {
		const auto rel = [](double x, double y) { return std::abs(x - y) / (std::max)({ std::abs(x), std::abs(y), 1.0e-12 }); };
		return (std::max)({ rel(a.x, b.x), rel(a.y, b.y), rel(a.z, b.z) });
	}

	std::vector<Vec3> Directions() {
		std::vector<Vec3> out;
		for (double theta : { 0.1, 0.6, 1.0, 1.35 }) {
			for (double phi : { 0.0, 1.3, 2.9, 4.4 }) {
				out.push_back(DirectionFromAngles(theta, phi));
			}
		}
		return out;
	}

	double ModelDifference(const NormalFormModel& a, const NormalFormModel& b) {
		double worst = 0.0;
		for (Vec3 v : Directions()) {
			for (Vec3 l : Directions()) {
				worst = (std::max)(worst, MaxRelative(a.Evaluate(l, v), b.Evaluate(l, v)));
			}
		}
		return worst;
	}

	// --- Value nodes ---

	// One value node by definition name, its unset inputs at their defaults.
	std::vector<Value> Node(std::string_view nodedef, std::initializer_list<std::pair<std::string_view, Value>> args, const SampleInputs* sample = nullptr) {
		const NodeDefId id = FindNodeDef(nodedef);
		Require(id != kInvalid, "no node definition " + std::string(nodedef));
		const NodeDef& def = GetNodeDef(id);
		std::vector<Value> inputs;
		for (const NodeDefInput& in : def.inputs) {
			inputs.push_back(in.defaultValue);
		}
		for (const auto& [name, value] : args) {
			const uint32_t k = def.InputIndex(name);
			Require(k != kInvalid, def.name + ": no input " + std::string(name));
			inputs[k] = value;
		}
		std::string error;
		const std::optional<std::vector<Value>> out = EvaluateValueNode(id, inputs, sample, error);
		Require(out.has_value(), def.name + ": " + error);
		return *out;
	}
	double F(std::string_view nodedef, std::initializer_list<std::pair<std::string_view, Value>> args) { return Node(nodedef, args)[0].f[0]; }

	void RequireNear(double got, double expected, double tolerance, const std::string& what) {
		Require(std::abs(got - expected) <= tolerance, what + Fmt(": %.17g, expected %.17g", got, expected));
	}

	void TestNumericEdges() {
		// numeric_edges.mtlx, case by case (language reference §2.3).
		RequireNear(F("ND_divide_float", { { "in1", Value::Float(3.0) }, { "in2", Value::Float(0.0) } }), 0.0, 0.0, "div_zero");
		const Value dv = Node("ND_divide_vector3", { { "in1", Value::Vector3(1.0, -2.0, 0.0) }, { "in2", Value::Vector3(0.0, 2.0, 0.0) } })[0];
		Require(dv.f[0] == 0.0 && dv.f[1] == -1.0 && dv.f[2] == 0.0, "div_zero_vec");
		RequireNear(F("ND_sqrt_float", { { "in", Value::Float(-4.0) } }), 0.0, 0.0, "sqrt_neg");
		RequireNear(F("ND_power_float", { { "in1", Value::Float(-2.0) }, { "in2", Value::Float(2.0) } }), 0.0, 0.0, "pow_neg_base");
		RequireNear(F("ND_power_float", { { "in1", Value::Float(0.0) }, { "in2", Value::Float(-1.0) } }), 0.0, 0.0, "pow_zero_neg");
		RequireNear(F("ND_power_float", { { "in1", Value::Float(0.0) }, { "in2", Value::Float(0.0) } }), 1.0, 0.0, "pow_zero_zero");
		RequireNear(F("ND_ln_float", { { "in", Value::Float(0.0) } }), std::log(static_cast<double>(FLT_MIN)), 0.0, "ln_zero");
		Require(std::abs(F("ND_ln_float", { { "in", Value::Float(0.0) } }) + 87.336544750553) < 1e-9, "ln_zero is not about -87.34");
		const Value nz = Node("ND_normalize_vector3", { { "in", Value::Vector3(0.0, 0.0, 0.0) } })[0];
		Require(nz.f[0] == 0.0 && nz.f[1] == 0.0 && nz.f[2] == 0.0, "normalize_zero");
		RequireNear(F("ND_clamp_float", { { "in", Value::Float(0.5) }, { "low", Value::Float(0.8) }, { "high", Value::Float(0.2) } }), 0.2, 0.0, "clamp_inverted");
		RequireNear(F("ND_smoothstep_float", { { "in", Value::Float(0.5) }, { "low", Value::Float(0.5) }, { "high", Value::Float(0.5) } }), 1.0, 0.0,
			"smoothstep_degenerate");
		RequireNear(F("ND_remap_float", { { "in", Value::Float(0.7) }, { "inlow", Value::Float(0.3) }, { "inhigh", Value::Float(0.3) },
										{ "outlow", Value::Float(2.0) }, { "outhigh", Value::Float(4.0) } }),
			2.0, 0.0, "remap_degenerate");
		RequireNear(F("ND_modulo_float", { { "in1", Value::Float(-0.25) }, { "in2", Value::Float(1.0) } }), 0.75, 0.0, "mod_negative");
		RequireNear(F("ND_modulo_float", { { "in1", Value::Float(0.75) }, { "in2", Value::Float(0.0) } }), 0.0, 0.0, "mod_zero");
		RequireNear(F("ND_acos_float", { { "in", Value::Float(1.5) } }), 0.0, 0.0, "acos_out_of_range");
		RequireNear(F("ND_atan2_float", { { "iny", Value::Float(0.0) }, { "inx", Value::Float(0.0) } }), 0.0, 0.0, "atan2_origin");
		RequireNear(F("ND_round_float", { { "in", Value::Float(2.5) } }), 2.0, 0.0, "round_half");
		RequireNear(F("ND_round_float", { { "in", Value::Float(3.5) } }), 4.0, 0.0, "round_half (odd)");
		Require(Node("ND_floor_integer", { { "in", Value::Float(1.0e20) } })[0].i == 2147483647, "floor_to_int_huge");
		Require(Node("ND_floor_integer", { { "in", Value::Float(std::numeric_limits<double>::quiet_NaN()) } })[0].i == 0, "float to int of NaN");
		Require(Node("ND_ceil_integer", { { "in", Value::Float(-1.0e20) } })[0].i == std::numeric_limits<int32_t>::min(), "float to int below range");
		Value singular = Value::Of(BaseType::Matrix33);
		const double s[9] = { 1.0, 2.0, 3.0, 2.0, 4.0, 6.0, 0.0, 0.0, 1.0 };
		std::copy(std::begin(s), std::end(s), singular.f.begin());
		const Value inv = Node("ND_invertmatrix_matrix33", { { "in", singular } })[0];
		Require(std::all_of(inv.f.begin(), inv.f.begin() + 9, [](double x) { return x == 0.0; }), "invert_singular");
		Require(std::isinf(F("ND_exp_float", { { "in", Value::Float(1000.0) } })), "exp_overflow is guarded");
		// min and max with equal operands return in1 (the sign of zero shows it).
		Require(std::signbit(F("ND_min_float", { { "in1", Value::Float(-0.0) }, { "in2", Value::Float(0.0) } })), "min(-0, 0) is not in1");
		Require(!std::signbit(F("ND_max_float", { { "in1", Value::Float(0.0) }, { "in2", Value::Float(-0.0) } })), "max(0, -0) is not in1");
		// The rules as the compiler's folding will call them.
		Require(rules::ToInteger(-2.7) == -2 && rules::Modulo(5.0, -3.0) == -1.0 && rules::Power(4.0, 0.5) == 2.0, "rules");
	}

	void TestAllPrimitivesEvaluate() {
		// Every primitive definition evaluates at its defaults (spaces filled where the default is empty).
		uint32_t count = 0;
		for (NodeDefId id = 0; id < NodeDefs().size(); ++id) {
			const NodeDef& def = GetNodeDef(id);
			if (def.cls != NodeDefClass::Primitive) {
				continue;
			}
			std::vector<Value> inputs;
			bool geometric = false;
			for (const NodeDefInput& in : def.inputs) {
				Value v = in.defaultValue;
				if ((in.name == "fromspace" || in.name == "tospace") && v.s.empty()) {
					v.s = in.name == "fromspace" ? "object" : "world";
				}
				geometric = geometric || !in.defaultGeomprop.empty();
				inputs.push_back(v);
			}
			std::string error;
			const std::optional<std::vector<Value>> out = EvaluateValueNode(id, inputs, nullptr, error);
			Require(out.has_value(), def.name + " does not evaluate: " + error);
			Require(out->size() == def.outputs.size(), def.name + ": output count");
			for (size_t k = 0; k < out->size(); ++k) {
				Require((*out)[k].type == def.outputs[k].type, def.name + ": output type");
				if (!geometric) {
					for (uint32_t c = 0; c < (*out)[k].Components(); ++c) {
						Require(std::isfinite((*out)[k].f[c]), def.name + ": a non-finite output at the defaults");
					}
				}
			}
			++count;
		}
		Require(count > 400, "fewer primitive definitions than the table holds");
	}

	void TestPrimitiveSemantics() {
		const Value v = Node("ND_add_vector3FA", { { "in1", Value::Vector3(1.0, 2.0, 3.0) }, { "in2", Value::Float(0.5) } })[0];
		Require(v.f[0] == 1.5 && v.f[2] == 3.5, "a float operand is not broadcast");
		Require(Node("ND_add_integer", { { "in1", Value::Integer(2147483647) }, { "in2", Value::Integer(1) } })[0].i == std::numeric_limits<int32_t>::min(),
			"integer add does not wrap");
		// Matrices: row-major, row vectors. Translation in the last row.
		Value t = Value::Identity(BaseType::Matrix44);
		t.f[12] = 10.0;
		t.f[13] = 20.0;
		t.f[14] = 30.0;
		const Value p = Node("ND_transformmatrix_vector3M4", { { "in", Value::Vector3(1.0, 2.0, 3.0) }, { "mat", t } })[0];
		Require(p.f[0] == 11.0 && p.f[1] == 22.0 && p.f[2] == 33.0, "transformmatrix is not (v, 1)·M");
		Value r = Value::Of(BaseType::Matrix33); // 90 degrees about z for row vectors: x -> y
		r.f[1] = 1.0;
		r.f[3] = -1.0;
		r.f[8] = 1.0;
		const Value rx = Node("ND_transformmatrix_vector3", { { "in", Value::Vector3(1.0, 0.0, 0.0) }, { "mat", r } })[0];
		Require(std::abs(rx.f[1] - 1.0) < 1e-15 && std::abs(rx.f[0]) < 1e-15, "v·M rotates the wrong way");
		const Value rr = Node("ND_multiply_matrix33", { { "in1", r }, { "in2", r } })[0];
		Require(rr.f[0] == -1.0 && rr.f[4] == -1.0, "matrix product");
		const Value id = Node("ND_divide_matrix33", { { "in1", r }, { "in2", r } })[0];
		Require(std::abs(id.f[0] - 1.0) < 1e-15 && std::abs(id.f[4] - 1.0) < 1e-15 && std::abs(id.f[1]) < 1e-15, "M / M is not the identity");
		RequireNear(Node("ND_determinant_matrix33", { { "in", r } })[0].f[0], 1.0, 1e-15, "determinant");
		const Value cm = Node("ND_creatematrix_vector3_matrix44",
			{ { "in1", Value::Vector3(1, 0, 0) }, { "in2", Value::Vector3(0, 1, 0) }, { "in3", Value::Vector3(0, 0, 1) }, { "in4", Value::Vector3(5, 6, 7) } })[0];
		Require(cm.f[12] == 5.0 && cm.f[15] == 1.0 && cm.f[3] == 0.0, "creatematrix rows");
		Require(Node("ND_extract_color3", { { "in", Value::Color3(0.1, 0.2, 0.3) }, { "index", Value::Integer(2) } })[0].f[0] == 0.3, "extract");
		Require(Node("ND_convert_boolean_float", { { "in", Value::Boolean(true) } })[0].f[0] == 1.0, "convert boolean");
		RequireNear(F("ND_ifgreater_float", { { "value1", Value::Float(2.0) }, { "value2", Value::Float(1.0) }, { "in1", Value::Float(7.0) }, { "in2", Value::Float(9.0) } }),
			7.0, 0.0, "ifgreater");
		RequireNear(F("ND_ifequal_float", { { "value1", Value::Float(1.0) }, { "value2", Value::Float(1.0) }, { "in1", Value::Float(7.0) }, { "in2", Value::Float(9.0) } }),
			7.0, 0.0, "ifequal");
		const Value mixed = Node("ND_mix_color3_color3", { { "fg", Value::Color3(1, 1, 1) }, { "bg", Value::Color3(0, 0, 0) }, { "mix", Value::Color3(0.25, 0.5, 1.0) } })[0];
		Require(mixed.f[0] == 0.25 && mixed.f[2] == 1.0, "mix is bg (1 - m) + fg m");
		const Value r2 = Node("ND_rotate2d_vector2", { { "in", Value::Vector2(1.0, 0.0) }, { "amount", Value::Float(90.0) } })[0];
		Require(std::abs(r2.f[0]) < 1e-6 && std::abs(r2.f[1] + 1.0) < 1e-6, "rotate2d by 90 degrees (MaterialX: (x, y) -> (ca x + sa y, -sa x + ca y))");
		const Value hsv = Node("ND_rgbtohsv_color3", { { "in", Value::Color3(0.2, 0.6, 0.4) } })[0];
		const Value rgb = Node("ND_hsvtorgb_color3", { { "in", hsv } })[0];
		Require(std::abs(rgb.f[0] - 0.2) < 1e-6 && std::abs(rgb.f[1] - 0.6) < 1e-6 && std::abs(rgb.f[2] - 0.4) < 1e-6, "hsv round trip");
		RequireNear(Node("ND_luminance_color3", { { "in", Value::Color3(1, 1, 1) } })[0].f[1], 0.2722287 + 0.6740818 + 0.0536895, 1e-6, "luminance");
		const Value flat = Node("ND_normalmap_float", { { "in", Value::Vector3(0.5, 0.5, 1.0) }, { "normal", Value::Vector3(0, 0, 1) },
															{ "tangent", Value::Vector3(1, 0, 0) }, { "bitangent", Value::Vector3(0, 1, 0) } })[0];
		Require(std::abs(flat.f[2] - 1.0) < 1e-6, "a flat normal map is not the normal");
		const Value over = Node("ND_over_color4", { { "fg", Value::Color4(0.5, 0.0, 0.0, 0.5) }, { "bg", Value::Color4(0.0, 0.0, 1.0, 1.0) } })[0];
		Require(over.f[0] == 0.5 && over.f[2] == 0.5 && over.f[3] == 1.0, "over");
		RequireNear(F("ND_burn_float", { { "fg", Value::Float(0.5) }, { "bg", Value::Float(0.75) } }), 0.5, 1e-7, "burn");
		RequireNear(F("ND_burn_float", { { "fg", Value::Float(0.0) }, { "bg", Value::Float(0.75) } }), 0.0, 0.0, "burn by zero");
		RequireNear(F("ND_screen_float", { { "fg", Value::Float(0.5) }, { "bg", Value::Float(0.5) } }), 0.75, 1e-15, "screen");
		const Value bb = Node("ND_blackbody", { { "temperature", Value::Float(6500.0) } })[0];
		Require(bb.f[0] > 0.9 && bb.f[0] < 1.2 && bb.f[2] > 0.8 && bb.f[2] < 1.2, "blackbody 6500 K is not near white");
		const std::vector<Value> ior = Node("ND_artistic_ior", { { "reflectivity", Value::Color3(0.5, 0.5, 0.5) }, { "edge_color", Value::Color3(0, 0, 0) } });
		const double n = ior[0].f[0], k = ior[1].f[0];
		RequireNear(((n - 1) * (n - 1) + k * k) / ((n + 1) * (n + 1) + k * k), 0.5, 1e-5, "artistic_ior reproduces its reflectivity");
		const Value rd = Node("ND_roughness_dual", { { "roughness", Value::Vector2(0.5, -1.0) } })[0];
		Require(std::abs(rd.f[0] - 0.25) < 1e-7 && rd.f[1] == rd.f[0], "roughness_dual");
		// splitlr at zero footprint is a step at the center.
		RequireNear(F("ND_splitlr_float", { { "valuel", Value::Float(1.0) }, { "valuer", Value::Float(2.0) }, { "center", Value::Float(0.5) },
											  { "texcoord", Value::Vector2(0.49, 0.0) } }),
			1.0, 0.0, "splitlr left");
		RequireNear(F("ND_splitlr_float", { { "valuel", Value::Float(1.0) }, { "valuer", Value::Float(2.0) }, { "center", Value::Float(0.5) },
											  { "texcoord", Value::Vector2(0.5, 0.0) } }),
			2.0, 0.0, "splitlr at the center");
		// Transforms read the sample's matrices.
		SampleInputs sample;
		Value o2w = Value::Identity(BaseType::Matrix44);
		o2w.f[0] = 2.0; // scale x by 2
		o2w.f[12] = 1.0;
		sample.values["matrix.object_to_world"] = o2w;
		const auto transform = [&](const char* nd, Value in) {
			return Node(nd, { { "in", in }, { "fromspace", Value::String("object") }, { "tospace", Value::String("world") } }, &sample)[0];
		};
		Require(transform("ND_transformpoint_vector3", Value::Vector3(1, 1, 1)).f[0] == 3.0, "transformpoint");
		Require(transform("ND_transformvector_vector3", Value::Vector3(1, 1, 1)).f[0] == 2.0, "transformvector has a translation");
		const Value tn = transform("ND_transformnormal_vector3", Value::Vector3(1, 1, 0));
		RequireNear(tn.f[0] / tn.f[1], 0.5, 1e-12, "transformnormal is not the inverse transpose");
	}

	void TestNoise() {
		double sum = 0.0, low = 1e9, high = -1e9;
		uint32_t n = 0;
		for (int i = 0; i < 40; ++i) {
			for (int j = 0; j < 40; ++j) {
				const Value uv = Value::Vector2(i * 0.173 - 3.0, j * 0.219 + 1.0);
				const double v = F("ND_noise2d_float", { { "texcoord", uv } });
				sum += v;
				low = std::min(low, v);
				high = std::max(high, v);
				++n;
				const double c = F("ND_cellnoise2d_float", { { "texcoord", uv } });
				Require(c >= 0.0 && c <= 1.0, "cell noise outside [0, 1]");
				const double w = F("ND_worleynoise2d_float", { { "texcoord", uv } });
				Require(w >= 0.0 && w < 1.5, "worley distance out of range");
			}
		}
		Require(low >= -1.0 && high <= 1.0 && high - low > 0.5 && std::abs(sum / n) < 0.1, Fmt("perlin range [%.3f, %.3f] mean %.3f", low, high, sum / n));
		Require(F("ND_noise2d_float", { { "texcoord", Value::Vector2(3.0, 5.0) } }) == 0.0, "perlin noise is not zero at lattice points");
		// One octave of fractal noise is the noise; a vector4's w is the float noise at MaterialX's offset.
		const Value p = Value::Vector3(0.3, 1.7, -2.2);
		RequireNear(F("ND_fractal3d_float", { { "position", p }, { "octaves", Value::Integer(1) } }), F("ND_noise3d_float", { { "position", p } }), 0.0,
			"fractal with one octave");
		const Value v4 = Node("ND_noise3d_vector4", { { "position", p } })[0];
		RequireNear(v4.f[3], F("ND_noise3d_float", { { "position", Value::Vector3(19.3, 74.7, 26.8) } }), 1e-6, "noise3d vector4 w");
		RequireNear(F("ND_noise2d_float", { { "texcoord", Value::Vector2(0.37, 0.61) } }), F("ND_noise2d_float", { { "texcoord", Value::Vector2(0.37, 0.61) } }),
			0.0, "noise is deterministic");
		const std::vector<Value> flake = Node("ND_flake3d", { { "position", Value::Vector3(0.123, 0.456, 0.789) }, { "normal", Value::Vector3(0, 0, 1) },
															   { "tangent", Value::Vector3(1, 0, 0) }, { "bitangent", Value::Vector3(0, 1, 0) } });
		Require(flake[2].f[0] >= 0.0 && flake[2].f[0] <= 1.0, "flake presence");
	}

	// --- Graphs ---

	struct Run {
		LinkResult link;
		ReferenceMaterial material;
	};

	ProviderRegistry& Host() {
		static ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			return r;
		}();
		return registry;
	}

	ReferenceMaterial Evaluate(const MaterialGraph& g, ReferenceInputs inputs = {}, bool allowErrors = false, const ProviderRegistry& registry = Host()) {
		const LinkResult link = Link(g, registry);
		MaterialReference ref(g, link, std::move(inputs), &BakedSlabTables());
		ReferenceMaterial m = ref.EvaluateMaterial();
		if (!allowErrors) {
			Require(!HasErrors(m.diagnostics), "reference errors:\n" + FormatDiagnostics(m.diagnostics) + DumpMaterialGraph(g));
		}
		return m;
	}

	void TestGraphEvaluation() {
		{
			// An image: MaterialX's (u, v) is sampled at (u, 1 - v); sRGB data is decoded.
			B b;
			const NodeId uv = b.Node("texcoord", BaseType::Vector2, {});
			const NodeId tex = b.NodeByDef(FindNodeDef("ND_image_color3"), std::vector<Arg>{ Arg("file", Value::Filename("albedo.png")), Arg("texcoord", B::Out(uv)) },
				"albedo", mg::ColorSpace::SrgbRec709);
			b.Outputs().surface = B::Out(b.Closure("br_slab", { Arg("diffuse_albedo", B::Out(tex)) }));
			const MaterialGraph g = b.Build();
			ReferenceInputs in;
			in.sample.values["uv0"] = Value::Vector2(0.25, 0.125);
			std::array<double, 2> seen{};
			in.texels = [&](const TextureQuery& q) -> std::optional<std::array<double, 4>> {
				seen = q.uv;
				return std::array<double, 4>{ 0.5, 0.5, 0.5, 1.0 };
			};
			const ReferenceMaterial m = Evaluate(g, in);
			Require(seen[0] == 0.25 && seen[1] == 0.875, "the sample is not at (u, 1 - v)");
			RequireNear(m.closures.at(0).parameters.diffuseAlbedo.x, std::pow((0.5 + 0.055) / 1.055, 2.4), 1e-12, "sRGB decode");
		}
		{
			// External values: bound from the sample, defaults, markers; a function; a stream present or absent.
			ProviderRegistry r = Host();
			ProviderRegistration snow;
			snow.name = "snow.depth";
			snow.type = { BaseType::Float, Space::None };
			snow.domain = ProviderDomain::Field;
			r.Register(snow);
			B fb;
			const Port x = fb.Parameter("x", { BaseType::Float, Space::None }, Value::Float(0.0));
			const NodeId sq = fb.Node("multiply", BaseType::Float, { Arg("in1", x), Arg("in2", x) });
			B b;
			const uint32_t square = b.AddFunction("ND_square", "square", std::move(fb), { { "out", B::Out(sq) } });
			const NodeId depth = b.External("snow.depth", { BaseType::Float, Space::None }, Value::Float(0.0));
			const NodeId wet = b.External("wetness", { BaseType::Float, Space::None }, Value::Float(0.3), MissingPolicy::Marker);
			const NodeId wear = b.GeomProp("wear", BaseType::Float, Value::Float(0.9));
			const NodeId call = b.Call(square, { Arg("x", B::Out(depth)) });
			const NodeId s = b.Closure("br_slab", { Arg("roughness", B::Out(call)), Arg("diffuse_roughness", B::Out(wet)), Arg("emission", B::Out(b.Node("combine3", BaseType::Color3,
				{ Arg("in1", B::Out(wear)), Arg("in2", B::Out(wear)), Arg("in3", B::Out(wear)) }))) });
			b.Outputs().surface = B::Out(s);
			const MaterialGraph g = b.Build();
			ReferenceInputs in;
			in.sample.values["snow.depth"] = Value::Float(0.5);
			ReferenceMaterial m = Evaluate(g, in, false, r);
			const SlabParameters& p = m.closures.at(0).parameters;
			Require(p.roughness == 0.25 && p.diffuseRoughness == 0.3 && p.emission.x == 0.9, "bound value, default, absent stream");
			Require(m.markers == std::vector<std::string>{ "wetness" }, "the marker is not recorded");
			in.sample.values["wear"] = Value::Float(0.1);
			m = Evaluate(g, in, false, r);
			Require(m.closures.at(0).parameters.emission.x == 0.1, "a present stream is not read");
		}
		{
			// Coverage connected, alpha cutoff, occlusion and displacement.
			B b;
			b.Outputs().surface = B::Out(b.Closure("br_slab", {}));
			b.Outputs().coverage = b.Float(0.25);
			b.Outputs().alphaMode = mg::AlphaMode::Mask;
			b.Outputs().alphaCutoff = b.Float(0.4);
			b.Outputs().occlusion = b.Float(0.7);
			b.Outputs().displacement = b.Float(0.01);
			const ReferenceMaterial m = Evaluate(b.Build());
			Require(m.coverage == 0.25 && m.alphaCutoff == 0.4 && m.occlusion == 0.7 && m.displacement && m.displacement->f[0] == 0.01, "outputs");
			Require(m.form.occlusion == 0.7, "occlusion does not reach the normal form");
		}
	}

	// --- Surfaces (SlabComposeTests' operator tests on the IR) ---

	NodeId Dielectric(B& b, Vec3 albedo, double roughness, const char* name = "dielectric") {
		return b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(albedo.x, albedo.y, albedo.z)), Arg("roughness", roughness) }, name);
	}
	NodeId Metal(B& b, Vec3 f0, double roughness) {
		return b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0, 0, 0)), Arg("f0", Value::Color3(f0.x, f0.y, f0.z)), Arg("roughness", roughness) }, "metal");
	}
	NodeId Coat(B& b, double f0, double roughness, Vec3 tint, double distance, double f90 = 1.0) {
		return b.Closure("br_slab",
			{ Arg("diffuse_albedo", Value::Color3(0, 0, 0)), Arg("f0", Value::Color3(f0, f0, f0)), Arg("f90", Value::Color3(f90, f90, f90)), Arg("roughness", roughness),
				Arg("medium", Value::Boolean(true)), Arg("medium_transmittance", Value::Color3(tint.x, tint.y, tint.z)), Arg("medium_distance", distance) },
			"coat");
	}

	ReferenceMaterial Surface(B& b, NodeId root) {
		b.Outputs().surface = B::Out(root);
		return Evaluate(b.Graph());
	}
	NormalFormModel Model(const ReferenceMaterial& m) { return NormalFormModel(m.form); }

	void TestCoverageLimits() {
		{
			B b;
			const NodeId a = Dielectric(b, { 0.7, 0.4, 0.2 }, 0.4);
			const NodeId zero = b.Weight(B::Out(a), 0.0);
			const NodeId one = b.Weight(B::Out(a), 1.0);
			const ReferenceMaterial mz = Surface(b, zero);
			Require(mz.coverage == 0.0, "Weight(A, 0) has coverage");
			const ReferenceMaterial m1 = Surface(b, one);
			const ReferenceMaterial ma = Surface(b, a);
			Require(ModelDifference(Model(m1), Model(ma)) < 1e-12, "Weight(A, 1) differs from A");
		}
		{
			B b;
			const NodeId a = Dielectric(b, { 0.7, 0.4, 0.2 }, 0.4);
			const NodeId m = Metal(b, { 0.95, 0.64, 0.54 }, 0.2);
			const NodeId mix0 = b.Mix(B::Out(a), B::Out(m), 0.0);
			const NodeId mix1 = b.Mix(B::Out(a), B::Out(m), 1.0);
			Require(ModelDifference(Model(Surface(b, mix0)), Model(Surface(b, a))) < 1e-12, "Mix(A, B, 0) differs from A");
			Require(ModelDifference(Model(Surface(b, mix1)), Model(Surface(b, m))) < 1e-12, "Mix(A, B, 1) differs from B");
		}
		{
			// An opaque top hides the base; a zero-coverage top is the base alone; an empty top is the base.
			B b;
			const NodeId top = Dielectric(b, { 0.3, 0.3, 0.3 }, 0.5, "opaque top");
			const NodeId base = Metal(b, { 0.95, 0.64, 0.54 }, 0.2);
			const NodeId layered = b.Layer(B::Out(top), B::Out(base), 1.0e-3);
			Require(ModelDifference(Model(Surface(b, layered)), Model(Surface(b, top))) < 1e-12, "an opaque top does not hide the base");
			const NodeId coat = Coat(b, 0.04, 0.1, Splat(1.0), 1.0e-3);
			const NodeId uncovered = b.Layer(B::Out(b.Weight(B::Out(coat), 0.0)), B::Out(base), 0.0);
			Require(ModelDifference(Model(Surface(b, uncovered)), Model(Surface(b, base))) < 1e-12, "a zero-coverage top is not the base alone");
			const NodeId emptyTop = b.Layer(Port{}, B::Out(base), 1.0e-3);
			Require(ModelDifference(Model(Surface(b, emptyTop)), Model(Surface(b, base))) < 1e-12, "an empty top is not the base");
			const NodeId thin = b.Layer(B::Out(coat), B::Out(base), 0.0);
			Require(ModelDifference(Model(Surface(b, thin)), Model(Surface(b, base))) > 0.05, "a zero-thickness top matches a zero-coverage one");
		}
	}

	void TestSharedMasks() {
		// A value node read by two weights is one variable (coverage 0.5); two equal literals are two (0.75).
		B b;
		const NodeId x = Coat(b, 0.04, 0.2, Splat(0.8), 1.0e-3);
		const NodeId y = Dielectric(b, { 0.5, 0.5, 0.5 }, 0.5, "y");
		const Port shared = b.Float(0.5);
		const NodeId correlated = b.Layer(B::Out(b.Weight(B::Out(x), shared)), B::Out(b.Weight(B::Out(y), shared)), 1.0e-3);
		const NodeId independent = b.Layer(B::Out(b.Weight(B::Out(x), 0.5)), B::Out(b.Weight(B::Out(y), 0.5)), 1.0e-3);
		const ReferenceMaterial mc = Surface(b, correlated);
		RequireNear(mc.coverage, 0.5, 1e-15, "shared masks");
		CoverageStatistics enumerated;
		Require(EnumerateCoverageStatistics(mc.lowered, kNoTextures, enumerated), "enumeration failed");
		RequireNear(enumerated.coverage, 0.5, 1e-15, "shared masks, enumerated");
		RequireNear(Surface(b, independent).coverage, 0.75, 1e-15, "independent masks");
		// A shared mask passed through a no-op (dot) or a function parameter stays one variable.
		B f;
		const Port in = f.Parameter("w", { BaseType::Float, Space::None }, Value::Float(0.0));
		const NodeId pass = f.Node("dot", BaseType::Float, { Arg("in", in) });
		const uint32_t fn = b.AddFunction("ND_pass", "pass", std::move(f), { { "out", B::Out(pass) } });
		const NodeId through = b.Call(fn, { Arg("w", shared) });
		const NodeId viaCall = b.Layer(B::Out(b.Weight(B::Out(x), shared)), B::Out(b.Weight(B::Out(y), B::Out(through))), 1.0e-3);
		RequireNear(Surface(b, viaCall).coverage, 0.5, 1e-15, "a mask through a function call");
	}

	void TestBeerLambert() {
		// Tint 0.5 at 1 mm crossed over 2 mm: T(1) = 0.25; over 0.5 mm: sqrt(0.5).
		B b;
		const NodeId coat = Coat(b, 0.0, 0.3, Splat(0.5), 1.0e-3, 0.0);
		const NodeId base = Dielectric(b, { 0.5, 0.5, 0.5 }, 0.5, "base");
		for (double thickness : { 2.0e-3, 0.5e-3 }) {
			const ReferenceMaterial m = Surface(b, b.Layer(B::Out(coat), B::Out(base), thickness));
			const NormalFormClosure* c = nullptr;
			for (const NormalFormClosure& x : m.form.closures) {
				if (x.parameters.hasMedium) {
					c = &x;
				}
			}
			Require(c && c->crossing == thickness, "the coat's crossing is not the layer's thickness");
			const double expected = thickness == 2.0e-3 ? 0.25 : std::sqrt(0.5);
			RequireNear(LeafTransmittanceOf(BakedSlabTables(), *c).x, expected, 1e-14, "Beer-Lambert through the layer");
		}
	}

	struct Lcg {
		uint64_t state = 0x9e3779b97f4a7c15ull;
		double Next() {
			state = state * 6364136223846793005ull + 1442695040888963407ull;
			return double(state >> 11) * 0x1.0p-53;
		}
	};

	void TestAggregateMatchesEnumeration() {
		Lcg rng;
		double worst = 0.0;
		for (int trial = 0; trial < 32; ++trial) {
			B b;
			const auto tint = [&] { return Vec3{ 0.2 + 0.8 * rng.Next(), 0.2 + 0.8 * rng.Next(), 0.2 + 0.8 * rng.Next() }; };
			const NodeId c1 = Coat(b, 0.04, 0.3, tint(), 1.0e-3);
			const NodeId c2 = Coat(b, 0.05, 0.2, tint(), 2.0e-3);
			const NodeId c3 = Coat(b, 0.04, 0.5, tint(), 0.5e-3);
			const NodeId opaque = Dielectric(b, { 0.5, 0.5, 0.5 }, 0.5, "opaque");
			const Port shared = b.Float(rng.Next());
			const NodeId top = b.Mix(B::Out(b.Weight(B::Out(c1), shared)), B::Out(c2), rng.Next());
			const NodeId middle = b.Layer(B::Out(b.Weight(B::Out(c3), rng.Next())), B::Out(b.Mix(B::Out(b.Weight(B::Out(opaque), shared)), B::Out(c1), rng.Next())),
				rng.Next() * 3.0e-3);
			const NodeId root = b.Weight(B::Out(b.Layer(B::Out(top), B::Out(middle), rng.Next() * 3.0e-3)), rng.Next());
			const ReferenceMaterial m = Surface(b, root);
			CoverageStatistics enumerated;
			Require(EnumerateCoverageStatistics(m.lowered, kNoTextures, enumerated), "enumeration failed");
			worst = (std::max)({ worst, std::abs(m.rootStatistics.coverage - enumerated.coverage), std::abs(m.rootStatistics.occupied.x - enumerated.occupied.x) });
		}
		Require(worst < 1e-14, Fmt("normal-form statistics differ from the enumerated paths by %.3g", worst));
	}

	void TestMixIsWeightedSum() {
		B b;
		const NodeId metal = Metal(b, { 0.95, 0.64, 0.54 }, 0.1);
		const NodeId dielectric = Dielectric(b, { 0.2, 0.4, 0.8 }, 0.9, "rough dielectric");
		const NormalFormModel mix = Model(Surface(b, b.Mix(B::Out(metal), B::Out(dielectric), 0.5)));
		const NormalFormModel a = Model(Surface(b, metal));
		const NormalFormModel d = Model(Surface(b, dielectric));
		for (Vec3 v : Directions()) {
			for (Vec3 l : Directions()) {
				Require(MaxRelative(mix.Evaluate(l, v), (a.Evaluate(l, v) + d.Evaluate(l, v)) * 0.5) < 1e-12, "a 50% mix is not the average of its parts");
			}
		}
		// Against the same surface built directly as a SlabGraph and flattened.
		SlabGraphBuilder sb;
		SlabDesc m = sb.DefaultSlabDesc();
		m.diffuseAlbedo = sb.Constant(0.0, 0.0, 0.0);
		m.f0 = sb.Constant(0.95, 0.64, 0.54);
		m.roughness = sb.Constant(0.1);
		SlabDesc di = sb.DefaultSlabDesc();
		di.diffuseAlbedo = sb.Constant(0.2, 0.4, 0.8);
		di.roughness = sb.Constant(0.9);
		sb.SetRoot(sb.Mix(sb.Slab(m), sb.Slab(di), sb.Constant(0.5)));
		const NormalFormModel direct(FlattenSurface(sb.Build(), kNoTextures));
		Require(ModelDifference(mix, direct) < 1e-12, "the IR's surface differs from the SlabGraph built directly");
	}

	void TestLayeredFurnace() {
		for (double coatRoughness : { 0.1, 0.5, 1.0 }) {
			B b;
			const NodeId coat = Coat(b, 0.04, coatRoughness, Splat(1.0), 1.0e-3);
			const NodeId base = Dielectric(b, Splat(1.0), 0.5, "white base");
			const NormalFormModel s = Model(Surface(b, b.Layer(B::Out(coat), B::Out(base), 1.0e-3)));
			for (double mu : { 0.95, 0.3 }) {
				const Vec3 albedo = s.DirectionalAlbedo(DirectionFromCosine(mu), 64);
				Require(albedo.x <= 1.01 && albedo.x > 0.97, Fmt("coat roughness %.2f, mu %.2f: albedo %.4f", coatRoughness, mu, albedo.x));
			}
		}
	}

	void TestEmission() {
		B b;
		const NodeId glow = b.Closure("br_slab", { Arg("emission", Value::Color3(2.0, 1.0, 0.5)) }, "glow");
		const NormalFormModel half = Model(Surface(b, b.Weight(B::Out(glow), 0.5)));
		Require(MaxRelative(half.Emission(DirectionFromCosine(0.7)), Vec3{ 1.0, 0.5, 0.25 }) < 1e-12, "Weight does not scale emission");
	}

	// --- Parameter mode ---

	void TestParameterMode() {
		const auto build = [](double m, MixMode mode) {
			B b;
			const NodeId rough = b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.8, 0.2, 0.1)), Arg("roughness", 0.9) }, "rough");
			const NodeId shiny = b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.0, 0.0, 0.0)), Arg("f0", Value::Color3(0.9, 0.9, 0.9)), Arg("roughness", 0.1) },
				"shiny");
			b.Outputs().surface = B::Out(b.Mix(B::Out(rough), B::Out(shiny), m, mode));
			return b.Build();
		};
		const ReferenceMaterial m0 = Evaluate(build(0.0, MixMode::Parameter));
		const ReferenceMaterial bgOnly = Evaluate(build(0.0, MixMode::Exact));
		Require(m0.form.closures.size() == 1 && ModelDifference(NormalFormModel(m0.form), NormalFormModel(bgOnly.form)) < 1e-12, "m = 0 is not bg");
		const ReferenceMaterial m1 = Evaluate(build(1.0, MixMode::Parameter));
		Require(m1.closures.at(0).node == "shiny", "m = 1 is not fg");
		// One closure, the fit's merge of the two.
		const ReferenceMaterial mh = Evaluate(build(0.5, MixMode::Parameter));
		Require(mh.form.closures.size() == 1, "a parameter mix keeps two closures");
		NormalFormClosure a, c;
		a.parameters = m0.closures.at(0).parameters;
		a.weight = 0.5;
		c.parameters = m1.closures.at(0).parameters;
		c.weight = 0.5;
		const NormalFormClosure merged = MergeClosures(BakedSlabTables(), a, c);
		RequireNear(mh.form.closures[0].parameters.roughness, merged.parameters.roughness, 1e-15, "the merge rule");
		// Continuity across the endpoints.
		const ReferenceMaterial near0 = Evaluate(build(1e-7, MixMode::Parameter));
		Require(ModelDifference(NormalFormModel(near0.form), NormalFormModel(m0.form)) < 1e-4, "a parameter mix is not continuous at 0");
		// Exact and parameter mixes keep the same coverage.
		RequireNear(mh.coverage, Evaluate(build(0.5, MixMode::Exact)).coverage, 1e-15, "coverage");
		// Without the tables the reference mixes exactly and says so.
		const MaterialGraph g = build(0.5, MixMode::Parameter);
		const LinkResult link = Link(g, Host());
		MaterialReference ref(g, link, {}, nullptr);
		const ReferenceMaterial noTables = ref.EvaluateMaterial();
		Require(HasErrors(noTables.diagnostics) && noTables.form.closures.size() == 2, "no tables: an exact mix with an error");
		// Structure through a weighted pair: weights blend, closures merge.
		B b;
		const NodeId s1 = b.Closure("br_slab", { Arg("roughness", 0.2) });
		const NodeId s2 = b.Closure("br_slab", { Arg("roughness", 0.6) });
		b.Outputs().surface = B::Out(b.Mix(B::Out(b.Weight(B::Out(s1), 0.2)), B::Out(b.Weight(B::Out(s2), 0.6)), 0.5, MixMode::Parameter));
		RequireNear(Evaluate(b.Build()).coverage, 0.4, 1e-15, "blended weights");
	}

	// --- Closure boundary and kinds ---

	void TestClosureBoundary() {
		B b;
		const NodeId inf = b.Node("exp", BaseType::Float, { Arg("in", 1000.0) });
		const NodeId zero = b.Node("normalize", BaseType::Vector3, { Arg("in", Value::Vector3(0, 0, 0)) });
		b.Outputs().surface = B::Out(b.Closure("br_slab", { Arg("roughness", B::Out(inf)), Arg("normal", B::Out(zero)) }, "slab"));
		ReferenceInputs in;
		in.sample.values["Nworld"] = Value::Vector3(0.0, 1.0, 0.0);
		const ReferenceMaterial m = Evaluate(b.Build(), in);
		Require(m.closures.at(0).parameters.roughness == 0.5, "a non-finite roughness is not its default");
		Require(m.closures.at(0).normal.y == 1.0, "a zero normal is not the geometric normal");
		Require(std::any_of(m.diagnostics.begin(), m.diagnostics.end(), [](const mg::Diagnostic& d) { return d.code == mg::DiagnosticCode::ReferenceValue && d.nodeName == "slab"; }),
			"no diagnostic for the replaced input");
	}

	// A registered kind for the test (id 16): a Lambertian lobe whose albedo is the base's diffuse albedo times the record's
	// tint. Payload p0.xyz: the albedo.
	class TintKind final : public ClosureKindModel {
	public:
		ClosureKind Id() const override { return static_cast<ClosureKind>(16); }
		std::string_view Name() const override { return "TEST_TINT"; }
		std::string_view HlslType() const override { return "TestTint"; }
		std::string_view HlslInclude() const override { return "testTint.hlsli"; }
		SurfaceResponse EvaluateLocal(const SlabTables&, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
			SurfaceResponse r;
			if (l.z > 0.0 && v.z > 0.0) {
				r.diffuse = AlbedoOf(c) * (1.0 / kPi);
			}
			return r;
		}
		SurfaceResponse Albedo(const SlabTables&, const SurfaceClosure& c, double) const override { return { AlbedoOf(c), Splat(0.0) }; }
		SurfaceResponse AverageAlbedo(const SlabTables&, const SurfaceClosure& c) const override { return { AlbedoOf(c), Splat(0.0) }; }
		bool LobeEligible(const SurfaceClosure&, uint32_t lobe) const override { return lobe == kDiffuseLobe; }
		Vec3 SampleLocal(const SlabTables&, const SurfaceClosure&, Vec3, double u0, double u1, uint32_t) const override {
			const double r = std::sqrt(u0), phi = 2.0 * kPi * u1;
			return { r * std::cos(phi), r * std::sin(phi), std::sqrt(std::max(0.0, 1.0 - u0)) };
		}
		double PdfLocal(const SlabTables&, const SurfaceClosure&, Vec3 l, Vec3, uint32_t) const override { return l.z > 0.0 ? l.z / kPi : 0.0; }
		ClosureShape Shape(const SlabTables&, const SurfaceClosure& c) const override { return { 1.0, AlbedoOf(c), Splat(0.0) }; }
		double GuideInverseEss(const SlabTables&, const SurfaceClosure&, double) const override { return 1.0; }
		KindWords EncodeRecord(std::span<const double> p) const override {
			KindWords r{};
			for (size_t k = 0; k < 3; ++k) {
				r[k] = std::bit_cast<uint32_t>(static_cast<float>(k < p.size() ? p[k] : 1.0));
			}
			return r;
		}
		SurfaceClosure FromBase(const SurfaceClosure& base, const KindWords& record) const override {
			const Vec3 albedo = SlabClosureParameters(base).diffuseAlbedo
				* Vec3{ std::bit_cast<float>(record[0]), std::bit_cast<float>(record[1]), std::bit_cast<float>(record[2]) };
			SurfaceClosure c;
			c.kind = Id();
			c.payload[0] = albedo.x;
			c.payload[1] = albedo.y;
			c.payload[2] = albedo.z;
			c.normal = base.normal;
			c.weight = base.weight;
			c.cover = base.cover;
			return c;
		}
		std::vector<SurfaceClosure> ExampleClosures() const override { return {}; }

	private:
		static constexpr double kPi = 3.14159265358979323846;
		static Vec3 AlbedoOf(const SurfaceClosure& c) { return { c.payload[0], c.payload[1], c.payload[2] }; }
	};

	void TestRegisteredKind() {
		static const TintKind kind;
		RegisterClosureKind(kind);
		KindSchema schema;
		schema.node = "br_test_tint";
		schema.nodedef = "ND_br_test_tint";
		schema.kind = kind.Id();
		KindSchemaInput albedo{ "albedo", { BaseType::Color3, Space::None }, Value::Color3(0.8, 0.8, 0.8), false, false, KindInputRole::DiffuseAlbedo, 0 };
		KindSchemaInput tint{ "tint", { BaseType::Color3, Space::None }, Value::Color3(1, 1, 1), false, false, KindInputRole::Record, 0 };
		KindSchemaInput normal{ "normal", { BaseType::Vector3, Space::World }, Value::Vector3(0, 0, 1), false, true, KindInputRole::Normal, 0 };
		schema.inputs = { albedo, tint, normal };
		RegisterKindSchema(schema);

		B b;
		const NodeId k = b.Closure("br_test_tint", { Arg("albedo", Value::Color3(0.5, 0.5, 0.5)), Arg("tint", Value::Color3(1.0, 0.5, 0.25)) }, "tinted");
		b.Outputs().surface = B::Out(k);
		const ReferenceMaterial m = Evaluate(b.Build());
		Require(m.closures.at(0).parameters.kind == kind.Id() && m.lowered.slabs.at(0).kind == kind.Id(), "the registered kind is not carried");
		Require(m.closures[0].parameters.kindRecord == kind.EncodeRecord(std::vector<double>{ 1.0, 0.5, 0.25 }), "the record is not the kind's encoding");
		// The kind's lobe: the tinted albedo over pi.
		const NormalFormModel model(m.form);
		const Vec3 f = model.Evaluate(DirectionFromCosine(0.5), DirectionFromCosine(0.8));
		Require(MaxRelative(f, Vec3{ 0.5, 0.25, 0.125 } * (1.0 / 3.14159265358979323846)) < 1e-6, "the registered kind's response");
	}

	// Test-only Distribution extensions (OP8.1). TEST_SCALE (id 24, one unit): amount and tilt, as floats in words 1-3, payload
	// p0-p2. TEST_OTHER (id 25, two units): k in word 4, payload p0. TEST_THIRD (id 26): no parameters.
	class TestExtension final : public ExtensionKindModel {
	public:
		TestExtension(uint32_t id, std::string_view name, uint32_t units, std::vector<KindRecordInput> parameters)
			: m_id(id), m_name(name), m_units(units), m_parameters(std::move(parameters)) {}
		ExtensionKind Id() const override { return static_cast<ExtensionKind>(m_id); }
		std::string_view Name() const override { return m_name; }
		std::string_view HlslType() const override { return "SlabExtensionTest"; }
		std::string_view HlslInclude() const override { return "TestKinds/testExtension.hlsli"; }
		uint32_t Units() const override { return m_units; }
		std::vector<KindRecordInput> ParameterInputs() const override { return m_parameters; }
		KindWords Encode(std::span<const double> p) const override {
			KindWords w{};
			for (size_t k = 0; k < p.size() && k < 3; ++k) {
				w[m_units == 2 ? 4 + k : 1 + k] = std::bit_cast<uint32_t>(static_cast<float>(p[k]));
			}
			return w;
		}
		KindPayload PayloadOf(const KindWords& w) const override {
			KindPayload p{};
			for (size_t k = 0; k < 3; ++k) {
				p[k] = std::bit_cast<float>(w[m_units == 2 ? 4 + k : 1 + k]);
			}
			return p;
		}
		std::vector<SurfaceExtension> ExampleExtensions() const override { return {}; }

	private:
		uint32_t m_id;
		std::string_view m_name;
		uint32_t m_units;
		std::vector<KindRecordInput> m_parameters;
	};

	const TestExtension& RegisterTestExtensions() {
		static const TestExtension scale(24, "TEST_SCALE", 1, { { "amount", 1, false, { 0.5, 0, 0, 0 } }, { "tilt", 2, false, { 1.0, 2.0, 0, 0 } } });
		static const TestExtension other(25, "TEST_OTHER", 2, { { "k", 1, false, { 3.0, 0, 0, 0 } } });
		static const TestExtension third(26, "TEST_THIRD", 1, {});
		static const bool once = [] {
			for (const TestExtension* e : { &scale, &other, &third }) {
				RegisterExtensionKind(*e);
				RegisterExtensionSchema(RegisteredExtensionSchema(*e));
			}
			return true;
		}();
		(void)once;
		return scale;
	}

	size_t CountCode(const std::vector<Diagnostic>& d, DiagnosticCode code) {
		return static_cast<size_t>(std::count_if(d.begin(), d.end(), [&](const Diagnostic& x) { return x.code == code; }));
	}

	// Extension nodes: applied, through the model's Encode and PayloadOf, to every closure that can take one.
	void TestExtensions() {
		const TestExtension& scale = RegisterTestExtensions();
		{
			B b;
			const NodeId a = b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.5, 0.4, 0.3)) }, "a");
			const NodeId fuzz = b.Closure("br_fuzz", { Arg("color", Value::Color3(0.9, 0.9, 0.9)), Arg("roughness", 0.5) }, "fuzz");
			const NodeId base = b.Closure("br_slab", { Arg("roughness", 0.2) }, "base");
			const NodeId layered = b.Layer(B::Out(fuzz), B::Out(base), 1.0e-3);
			const NodeId mix = b.Mix(B::Out(a), B::Out(layered), 0.5);
			b.Outputs().surface = B::Out(b.Extension("br_ext_test_scale", B::Out(mix), { Arg("amount", 0.25) }, "scale"));
			const ReferenceMaterial m = Evaluate(b.Build());
			Require(!m.proxy && m.closures.size() == 3, "three closures");
			const KindPayload expected = scale.PayloadOf(scale.Encode(std::vector<double>{ 0.25, 1.0, 2.0 }));
			for (const ReferenceClosure& c : m.closures) {
				if (c.parameters.kind == ClosureKind::Fuzz) {
					Require(c.extensions.empty(), "a Fuzz takes no Distribution extension");
					continue;
				}
				Require(c.extensions.size() == 1 && c.extensions[0].kind == scale.Id() && c.extensions[0].payload == expected && c.extensions[0].strength == 1.0,
					"the slab " + c.node + " carries the extension with the model's payload");
			}
			Require(CountCode(m.diagnostics, DiagnosticCode::Extension) == 1, "one warning: the Fuzz cannot take it\n" + FormatDiagnostics(m.diagnostics));
			// The form's response does not change (a Distribution extension modulates only the GPU's specular lobe here).
			B plain;
			const NodeId pa = plain.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.5, 0.4, 0.3)) }, "a");
			plain.Outputs().surface = B::Out(pa);
			Require(Evaluate(plain.Build()).closures[0].extensions.empty(), "no extension without the node");
		}
		{
			// A chain on one closure: the glint first, then the extension nodes inner first, at most two, one of each kind.
			const auto chain = [](bool glint, std::initializer_list<const char*> nodes) {
				B b;
				Port p = B::Out(b.Closure("br_slab", { Arg("roughness", 0.3), Arg("glint", Value::Boolean(glint)) }, "slab"));
				int k = 0;
				for (const char* node : nodes) {
					p = B::Out(b.Extension(node, p, {}, "e" + std::to_string(k++)));
				}
				b.Outputs().surface = p;
				return Evaluate(b.Build());
			};
			const ReferenceMaterial two = chain(false, { "br_ext_test_scale", "br_ext_test_other", "br_ext_test_third" });
			Require(two.closures[0].extensions.size() == 2 && two.closures[0].extensions[0].kind == static_cast<ExtensionKind>(24)
					&& two.closures[0].extensions[1].kind == static_cast<ExtensionKind>(25) && two.closures[0].extensions[1].payload[0] == 3.0,
				"two extensions, inner first, the second's default parameter");
			Require(CountCode(two.diagnostics, DiagnosticCode::Extension) == 1, "the third is skipped with a warning");
			const ReferenceMaterial glinted = chain(true, { "br_ext_test_scale", "br_ext_test_other" });
			Require(glinted.closures[0].glint && glinted.closures[0].extensions.size() == 1 && CountCode(glinted.diagnostics, DiagnosticCode::Extension) == 1,
				"the glint counts: one more fits");
			const ReferenceMaterial twice = chain(false, { "br_ext_test_scale", "br_ext_test_scale" });
			Require(twice.closures[0].extensions.size() == 1 && CountCode(twice.diagnostics, DiagnosticCode::Extension) == 1, "one of each kind");
		}
	}

	// --- Fixtures ---

	void TestFixtureSurfaces() {
		// mix3_kinds.mtlx's shape (two texture masks over three closures): weights (1 - m1)(1 - m2), m1 (1 - m2), m2 under no
		// cover. With three Slabs here; the fixture's Fuzz and registered kind are checked below.
		const auto mix3 = [](bool fuzz, bool registered) {
			B b;
			const NodeId tex = b.Node("image", BaseType::Vector3, { Arg("file", Value::Filename("textures/mix3_masks.png")) }, "mask_tex");
			const NodeId m1 = b.Node("extract", BaseType::Float, { Arg("in", B::Out(tex)), Arg("index", Value::Integer(0)) }, "m1");
			const NodeId m2 = b.Node("extract", BaseType::Float, { Arg("in", B::Out(tex)), Arg("index", Value::Integer(1)) }, "m2");
			const NodeId metal = b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0, 0, 0)), Arg("f0", Value::Color3(0.95, 0.64, 0.54)), Arg("roughness", 0.3) },
				"painted_metal");
			const NodeId felt = fuzz ? b.Closure("br_fuzz", { Arg("color", Value::Color3(0.6, 0.1, 0.1)), Arg("roughness", 0.7) }, "felt")
									 : b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.6, 0.1, 0.1)), Arg("roughness", 0.7) }, "felt");
			const NodeId clay = registered ? b.Closure("br_test_tint", { Arg("albedo", Value::Color3(0.55, 0.4, 0.3)) }, "clay")
										   : b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.55, 0.4, 0.3)) }, "clay");
			const NodeId mf = b.Mix(B::Out(metal), B::Out(felt), B::Out(m1), MixMode::Exact, "metal_felt");
			b.Outputs().surface = B::Out(b.Mix(B::Out(mf), B::Out(clay), B::Out(m2), MixMode::Exact, "all_three"));
			return b.Build();
		};
		ReferenceInputs in;
		in.sample.values["uv0"] = Value::Vector2(0.5, 0.5);
		in.texels = [](const TextureQuery&) { return std::optional<std::array<double, 4>>({ 0.3, 0.6, 0.0, 1.0 }); };
		const ReferenceMaterial m = Evaluate(mix3(false, false), in);
		std::vector<double> weights;
		for (const NormalFormClosure& c : m.form.closures) {
			weights.push_back(c.weight);
		}
		std::sort(weights.begin(), weights.end());
		std::vector<double> expected{ 0.7 * 0.4, 0.3 * 0.4, 0.6 };
		std::sort(expected.begin(), expected.end());
		Require(weights.size() == 3, "mix3: not three closures");
		for (size_t k = 0; k < 3; ++k) {
			RequireNear(weights[k], expected[k], 1e-12, "mix3 weights");
		}
		// As the fixture has it, with a Fuzz and a registered kind under Mixes. The language and its normal form place any kind
		// anywhere a closure may be (Materials_Graph_IR.md §9); SlabGraph's render-path placement rules do not apply here. The
		// form is the three closures with the same weights, and a Mix is the weighted sum of its sides' closures (no cover).
		for (const auto& [fuzz, registered] : { std::pair{ true, false }, std::pair{ false, true }, std::pair{ true, true } }) {
			const ReferenceMaterial r = Evaluate(mix3(fuzz, registered), in);
			Require(!r.proxy && r.form.closures.size() == 3, "mix3 with kinds: not three closures");
			std::vector<std::pair<double, ClosureKind>> got;
			for (const NormalFormClosure& c : r.form.closures) {
				Require(c.crossing < 0.0, "mix3 with kinds: a closure under a cover");
				got.emplace_back(c.weight, c.parameters.kind);
			}
			std::sort(got.begin(), got.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
			// Sorted weights: felt 0.12, metal 0.28, clay 0.6.
			Require(got[0].second == (fuzz ? ClosureKind::Fuzz : ClosureKind::Slab), "mix3: the felt's kind");
			Require(got[2].second == (registered ? static_cast<ClosureKind>(16) : ClosureKind::Slab), "mix3: the clay's kind");
			for (size_t k = 0; k < 3; ++k) {
				RequireNear(got[k].first, expected[k], 1e-12, "mix3 weights with kinds");
			}
			// The response is the weighted sum of one-closure forms.
			const NormalFormModel whole(r.form);
			for (Vec3 l : Directions()) {
				const Vec3 v = DirectionFromCosine(0.7);
				Vec3 sum = Splat(0.0);
				for (const NormalFormClosure& c : r.form.closures) {
					NormalForm one;
					NormalFormClosure single = c;
					single.weight = 1.0;
					single.path.clear();
					one.closures.push_back(single);
					sum = sum + NormalFormModel(one).Evaluate(l, v) * c.weight;
				}
				Require(MaxRelative(whole.Evaluate(l, v), sum) < 1e-9, "mix3 with kinds: not the weighted sum of its closures");
			}
		}

		// layer_over_mix.mtlx as the fixture has it: a coat (dielectric cover) and a Fuzz mixed on a Layer's top over one slab.
		// Three closures, one cover group whose two covers are exclusive, the base not duplicated.
		{
			B lb;
			const NodeId topMask = lb.Node("image", BaseType::Float, { Arg("file", Value::Filename("textures/coat_fuzz_mask.png")) }, "mask");
			const NodeId coat = Coat(lb, 0.04, 0.05, { 0.9, 0.7, 0.5 }, 5.0e-4);
			const NodeId dust = lb.Closure("br_fuzz", { Arg("color", Value::Color3(0.7, 0.7, 0.65)), Arg("roughness", 0.8) }, "dust");
			const NodeId top = lb.Mix(B::Out(coat), B::Out(dust), B::Out(topMask), MixMode::Exact, "top");
			const NodeId wood = Dielectric(lb, { 0.45, 0.25, 0.1 }, 0.6, "wood");
			lb.Outputs().surface = B::Out(lb.Layer(B::Out(top), B::Out(wood), 5.0e-4, 1.0, "varnished"));
			const ReferenceMaterial r = Evaluate(lb.Build(), in);
			const NormalFormCounts counts = CountNormalForm(r.form);
			Require(counts.closures == 3 && counts.groups == 1 && counts.coverReferences == 2,
				Fmt("layer over mix (fixture): %.0f closures, %.0f groups, %.0f cover references", counts.closures, counts.groups, counts.coverReferences));
		}

		// layer_over_mix.mtlx's shape with a Slab second cover: three closures, one cover group whose two covers are exclusive.
		B b;
		const NodeId mask = b.Node("image", BaseType::Float, { Arg("file", Value::Filename("textures/coat_fuzz_mask.png")) }, "mask");
		const NodeId coat = Coat(b, 0.04, 0.05, { 0.9, 0.7, 0.5 }, 1.0e-3);
		const NodeId fuzz = b.Closure("br_fuzz", { Arg("color", Value::Color3(0.9, 0.9, 0.9)), Arg("roughness", 0.6) }, "fuzz");
		const NodeId base = Dielectric(b, { 0.4, 0.2, 0.1 }, 0.6, "base");
		const NodeId fuzzOver = b.Layer(B::Out(fuzz), B::Out(base), 1.0e-3);
		b.Outputs().surface = B::Out(b.Layer(B::Out(b.Mix(B::Out(coat), B::Out(b.Weight(B::Out(coat), 1.0)), B::Out(mask))), B::Out(fuzzOver), 1.0e-3));
		const ReferenceMaterial lm = Evaluate(b.Build(), in);
		const NormalFormCounts counts = CountNormalForm(lm.form);
		Require(counts.closures == 4 && counts.groups == 2, Fmt("layer over mix: %.0f closures, %.0f groups", counts.closures, counts.groups));
	}

	struct TestCase {
		const char* name;
		void (*fn)();
	};

} // namespace

int main() {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	const TestCase tests[] = {
		{ "NumericEdges", TestNumericEdges },
		{ "AllPrimitivesEvaluate", TestAllPrimitivesEvaluate },
		{ "PrimitiveSemantics", TestPrimitiveSemantics },
		{ "Noise", TestNoise },
		{ "GraphEvaluation", TestGraphEvaluation },
		{ "CoverageLimits", TestCoverageLimits },
		{ "SharedMasks", TestSharedMasks },
		{ "BeerLambert", TestBeerLambert },
		{ "AggregateMatchesEnumeration", TestAggregateMatchesEnumeration },
		{ "MixIsWeightedSum", TestMixIsWeightedSum },
		{ "LayeredFurnace", TestLayeredFurnace },
		{ "Emission", TestEmission },
		{ "ParameterMode", TestParameterMode },
		{ "ClosureBoundary", TestClosureBoundary },
		{ "RegisteredKind", TestRegisteredKind },
		{ "Extensions", TestExtensions },
		{ "FixtureSurfaces", TestFixtureSurfaces },
	};
	int failures = 0;
	for (const TestCase& test : tests) {
		try {
			test.fn();
			std::printf("PASS %s\n", test.name);
		} catch (const std::exception& e) {
			std::printf("FAIL %s: %s\n", test.name, e.what());
			++failures;
		}
	}
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
