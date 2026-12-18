// The material compiler's front half (Materials_Overhaul_Plan.md §4.1 stages 1-5, §5.4, §17 OP2; docs/material/
// Materials_Compiler.md): program identity under reordering, renaming and value edits and its change under structural edits,
// constant layouts and their round trip, instance rebuilds, slices' requirement sets, coverage classes on purpose-built graphs,
// coalescing families, and the compile-evaluate check (the program with its instance data evaluates as the source does) on
// exact and binary32 instance values. The fixtures and MaterialX's test suite run in MaterialCompilerFixtureTests. CPU only.

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialCoverage.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabTables.h"

using namespace slab;
using namespace slab::mg;
using mg::NodeId;
using mg::Value;

namespace {

	void Require(bool condition, const std::string &message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	using B = MaterialGraphBuilder;

	ProviderRegistry &Host() {
		static ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			return r;
		}();
		return registry;
	}

	// A texel that depends on the file and the coordinate; an empty name is the neutral white.
	ReferenceInputs Inputs() {
		ReferenceInputs in;
		in.sample.values["uv0"] = Value::Vector2(0.25, 0.8);
		in.sample.values["uv1"] = Value::Vector2(0.6, 0.1);
		in.sample.values["Pobject"] = Value::Vector3(0.3, -0.2, 0.9);
		in.sample.values["Pworld"] = Value::Vector3(1.3, 0.2, -0.4);
		in.sample.values["time"] = Value::Float(2.5);
		in.sample.values["material.uvScale"] = Value::Vector2(2.0, 3.0);
		in.sample.values["material.fade"] = Value::Float(0.7);
		in.sample.values["instance.tint"] = Value::Color3(0.9, 0.5, 0.2);
		in.texels = [](const TextureQuery &q) -> std::optional<std::array<double, 4>> {
			if (q.file.empty()) {
				return std::array<double, 4>{1.0, 1.0, 1.0, 1.0};
			}
			const double k = 0.137 * static_cast<double>(q.file.size() % 7);
			const auto frac = [](double x) { return x - std::floor(x); };
			return std::array<double, 4>{frac(0.3 + k + 0.5 * q.uv[0]), frac(0.6 + 0.7 * q.uv[1] + k), 0.25 + 0.5 * q.uv[0] * q.uv[1],
										 frac(0.4 + 0.5 * q.uv[0] + k)};
		};
		return in;
	}

	CompileResult Compile(const MaterialGraph &g, const CompileOptions &options = {}) {
		CompileResult r = CompileMaterial(g, Host(), options);
		Require(r.Ok(), g.name + ": does not compile:\n" + FormatDiagnostics(r.diagnostics));
		return r;
	}

	// The compile-evaluate check at f64 (tight) and at the block's binary32 values (loose).
	void RequireEquivalent(const MaterialGraph &g, const CompileResult &r, const std::string &what) {
		EquivalenceOptions exact;
		exact.tables = &BakedSlabTables();
		const EquivalenceReport e = CheckEquivalence(g, *r.program, r.instance, Host(), Inputs(), exact);
		Require(e.equal, what + ": the program does not evaluate as the source (exact): " + e.mismatch + "\n" + DescribeProgram(*r.program));
		Require(e.compared > 0, what + ": nothing compared");
		EquivalenceOptions block = exact;
		block.values = InstanceValues::Block;
		block.tolerance = 2e-5;
		const EquivalenceReport b = CheckEquivalence(g, *r.program, r.instance, Host(), Inputs(), block);
		Require(b.equal, what + ": the program does not evaluate as the source (block): " + b.mismatch);
	}

	// --- Layouts ---

	void TestLayouts() {
		const std::vector<BaseType> types{BaseType::Float,	  BaseType::Color3,	 BaseType::Float,	BaseType::Vector2,
										  BaseType::Matrix33, BaseType::Integer, BaseType::Vector4, BaseType::Boolean};
		uint32_t size = 0;
		const std::vector<uint32_t> offsets = PackConstantLayout(types, size);
		// float 0; color3 fills row 0; float opens row 1; vector2 at 20; matrix33 rows 2-4; integer at 28 (row 1's last word);
		// vector4 row 5; every row is full, so the boolean opens row 6.
		Require(offsets[0] == 0 && offsets[1] == 4 && offsets[2] == 16 && offsets[3] == 20 && offsets[4] == 32 && offsets[5] == 28 && offsets[6] == 80,
				"PackConstantLayout offsets");
		Require(offsets[7] == 96 && size == 112, "PackConstantLayout: the boolean or the size");
		for (size_t k = 0; k < types.size(); ++k) {
			const uint32_t s = ConstantSlotSize(types[k]);
			Require(offsets[k] % 4 == 0, "a slot is not word aligned");
			if (types[k] != BaseType::Matrix33) {
				Require(offsets[k] / 16 == (offsets[k] + s - 1) / 16, "a slot straddles a 16-byte row");
			}
		}
		ConstantLayout layout;
		layout.size = size;
		std::vector<Value> values{
			Value::Float(0.5),	 Value::Color3(0.25, -1.5, 3.0), Value::Float(-0.125), Value::Vector2(7.0, 8.0), Value::Identity(BaseType::Matrix33),
			Value::Integer(-42), Value::Vector4(1, 2, 3, 4),	 Value::Boolean(true)};
		values[4].f[1] = 0.75;
		values[4].f[7] = -2.0;
		for (size_t k = 0; k < types.size(); ++k) {
			ConstantSlot slot;
			slot.type = types[k];
			slot.offset = offsets[k];
			slot.size = ConstantSlotSize(types[k]);
			layout.slots.push_back(slot);
		}
		const std::vector<uint8_t> block = EncodeConstantBlock(layout, values);
		Require(block.size() == size, "the block's size");
		const std::vector<Value> back = DecodeConstantBlock(layout, block);
		for (size_t k = 0; k < values.size(); ++k) {
			Require(back[k] == values[k], std::string("the block does not round-trip a ") + TypeName(types[k]));
		}
		// Binary32 rounding is what the block holds.
		const std::vector<uint8_t> rounded =
			EncodeConstantBlock(layout, std::vector<Value>{Value::Float(0.1), values[1], values[2], values[3], values[4], values[5], values[6], values[7]});
		Require(DecodeConstantBlock(layout, rounded)[0].f[0] == static_cast<double>(0.1f), "binary32 rounding");
	}

	// --- Identity ---

	// albedo = image(file) * tint, roughness from a second texture's red channel, a coat over a base. `order` permutes the
	// builder's insertion order, `suffix` renames every node, `v` scales the values.
	MaterialGraph Textured(int order, const std::string &suffix, double v, const std::string &file = "albedo.png", const std::string &file2 = "rough.png") {
		B b("textured" + suffix);
		NodeId tex = kInvalid, rough = kInvalid, r = kInvalid, tint = kInvalid;
		const auto texture = [&] {
			tex = b.NodeByDef(FindNodeDef("ND_image_color3"), std::vector<Arg>{Arg("file", Value::Filename(file))}, "tex" + suffix, mg::ColorSpace::SrgbRec709);
		};
		const auto roughness = [&] {
			rough = b.Node("image", BaseType::Vector3, {Arg("file", Value::Filename(file2))}, "rtex" + suffix);
			r = b.Node("extract", BaseType::Float, {Arg("in", B::Out(rough)), Arg("index", Value::Integer(0))}, "r" + suffix);
		};
		if (order == 0) {
			texture();
			roughness();
		} else {
			roughness();
			texture();
		}
		tint = b.Node("multiply", BaseType::Color3, {Arg("in1", B::Out(tex)), Arg("in2", Value::Color3(0.9 * v, 0.8 * v, 0.7 * v))}, "tint" + suffix);
		NodeId base = kInvalid, coat = kInvalid;
		const auto mkBase = [&] { base = b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(tint)), Arg("roughness", B::Out(r))}, "base" + suffix); };
		const auto mkCoat = [&] {
			coat = b.Closure("br_slab",
							 {Arg("diffuse_albedo", Value::Color3(0, 0, 0)), Arg("f0", Value::Color3(0.04, 0.04, 0.04)), Arg("roughness", 0.1 * v),
							  Arg("medium", Value::Boolean(true)), Arg("medium_transmittance", Value::Color3(0.9, 0.85, 0.8)), Arg("medium_distance", 0.5)},
							 "coat" + suffix);
		};
		if (order == 0) {
			mkBase();
			mkCoat();
		} else {
			mkCoat();
			mkBase();
		}
		b.Outputs().surface = B::Out(b.Layer(B::Out(coat), B::Out(base), 1.0e-3 * v, 1.0, "layer" + suffix));
		return b.Build();
	}

	void TestIdentity() {
		const MaterialGraph a = Textured(0, "", 1.0);
		const CompileResult ra = Compile(a);
		RequireEquivalent(a, ra, "textured");
		const ProgramHash h = ra.program->hash;
		{
			// The check sees a wrong instance: a slot value or a texture changed.
			EquivalenceOptions o;
			o.tables = &BakedSlabTables();
			for (int which = 0; which < 2; ++which) {
				Instance wrong = ra.instance;
				if (which == 0) {
					Require(!wrong.values.empty(), "no material constants");
					for (Value &v : wrong.values) {
						if (IsFloatValued(v.type)) {
							v.f[0] += 0.05;
						}
					}
				} else {
					wrong.bindings.at(0).file += "x";
				}
				const EquivalenceReport e = CheckEquivalence(a, *ra.program, wrong, Host(), Inputs(), o);
				Require(!e.equal, "the compile-evaluate check misses a wrong instance (" + std::to_string(which) + ", compared " + std::to_string(e.compared) +
									  ", worst " + std::to_string(e.worst) + ")");
			}
		}
		if (std::getenv("MATERIAL_COMPILER_DESCRIBE")) {
			std::printf("%s", DescribeProgram(*ra.program).c_str());
		}
		// Reordered, renamed, other values, other texture names: the same program.
		for (const MaterialGraph &g : {Textured(1, "", 1.0), Textured(0, "_renamed", 1.0), Textured(1, "_x", 0.6, "other.png", "other_rough.png")}) {
			const CompileResult r = Compile(g);
			Require(r.program->hash == h,
					g.name + ": a different program for a reorder, rename or value edit\n" + DescribeProgram(*ra.program) + DescribeProgram(*r.program));
			RequireEquivalent(g, r, g.name);
			std::vector<Diagnostic> d;
			const std::optional<Instance> inst = RebuildInstance(*ra.program, g, Host(), {}, &d);
			Require(inst.has_value(), g.name + ": RebuildInstance fails for a value edit");
			Require(inst->bindings == r.instance.bindings && inst->block == r.instance.block, g.name + ": the rebuilt instance differs");
			// The source graph and the shared program with the rebuilt instance agree.
			EquivalenceOptions o;
			o.tables = &BakedSlabTables();
			Require(CheckEquivalence(g, *ra.program, *inst, Host(), Inputs(), o).equal, g.name + ": the rebuilt instance on the shared program");
		}
		// The two textures named alike: one role, a different program (the sharing pattern is structure).
		// sRGB on the albedo and not on the roughness: one file read at two colour spaces is two roles (two views), so naming
		// both textures alike is a value edit.
		const CompileResult same = Compile(Textured(0, "", 1.0, "same.png", "same.png"));
		Require(ra.program->roles.size() == 2 && same.program->roles.size() == 2, "a texture read at two colour spaces shares a role");
		Require(same.program->hash == h, "one file at two colour spaces changes the program");
		{
			// A structural edit: the tint as an add.
			B b("structural");
			const NodeId tex =
				b.NodeByDef(FindNodeDef("ND_image_color3"), std::vector<Arg>{Arg("file", Value::Filename("albedo.png"))}, "tex", mg::ColorSpace::SrgbRec709);
			const NodeId rough = b.Node("image", BaseType::Vector3, {Arg("file", Value::Filename("rough.png"))}, "rtex");
			const NodeId r = b.Node("extract", BaseType::Float, {Arg("in", B::Out(rough)), Arg("index", Value::Integer(0))}, "r");
			const NodeId tint = b.Node("add", BaseType::Color3, {Arg("in1", B::Out(tex)), Arg("in2", Value::Color3(0.9, 0.8, 0.7))}, "tint");
			const NodeId base = b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(tint)), Arg("roughness", B::Out(r))}, "base");
			const NodeId coat =
				b.Closure("br_slab",
						  {Arg("diffuse_albedo", Value::Color3(0, 0, 0)), Arg("f0", Value::Color3(0.04, 0.04, 0.04)), Arg("roughness", 0.1),
						   Arg("medium", Value::Boolean(true)), Arg("medium_transmittance", Value::Color3(0.9, 0.85, 0.8)), Arg("medium_distance", 0.5)},
						  "coat");
			b.Outputs().surface = B::Out(b.Layer(B::Out(coat), B::Out(base), 1.0e-3));
			const MaterialGraph g = b.Build();
			const CompileResult r2 = Compile(g);
			Require(r2.program->hash != h, "a structural edit keeps the program");
			std::vector<Diagnostic> d;
			Require(!RebuildInstance(*ra.program, g, Host(), {}, &d).has_value() && !d.empty(), "RebuildInstance accepts a structural edit");
			RequireEquivalent(g, r2, "structural");
		}
		// Commutative operands: the tint's operands swapped is the same program.
		{
			B b("swapped");
			const NodeId rough = b.Node("image", BaseType::Vector3, {Arg("file", Value::Filename("rough.png"))}, "rtex");
			const NodeId r = b.Node("extract", BaseType::Float, {Arg("in", B::Out(rough)), Arg("index", Value::Integer(0))}, "r");
			const NodeId tex =
				b.NodeByDef(FindNodeDef("ND_image_color3"), std::vector<Arg>{Arg("file", Value::Filename("albedo.png"))}, "tex", mg::ColorSpace::SrgbRec709);
			const NodeId tint = b.Node("multiply", BaseType::Color3, {Arg("in1", Value::Color3(0.9, 0.8, 0.7)), Arg("in2", B::Out(tex))}, "tint");
			const NodeId coat =
				b.Closure("br_slab",
						  {Arg("diffuse_albedo", Value::Color3(0, 0, 0)), Arg("f0", Value::Color3(0.04, 0.04, 0.04)), Arg("roughness", 0.1),
						   Arg("medium", Value::Boolean(true)), Arg("medium_transmittance", Value::Color3(0.9, 0.85, 0.8)), Arg("medium_distance", 0.5)},
						  "coat");
			const NodeId base = b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(tint)), Arg("roughness", B::Out(r))}, "base");
			b.Outputs().surface = B::Out(b.Layer(B::Out(coat), B::Out(base), 1.0e-3));
			const MaterialGraph g = b.Build();
			const CompileResult r2 = Compile(g);
			Require(r2.program->hash == h, "swapped commutative operands change the program\n" + DescribeProgram(*ra.program) + DescribeProgram(*r2.program));
			RequireEquivalent(g, r2, "swapped");
		}
	}

	// --- Endpoints, masks, functions ---

	MaterialGraph MixOf(double m, MixMode mode = MixMode::Exact) {
		B b("mix");
		const NodeId tex = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("felt.png"))}, "felt_tex");
		const NodeId metal =
			b.Closure("br_slab", {Arg("diffuse_albedo", Value::Color3(0, 0, 0)), Arg("f0", Value::Color3(0.95, 0.64, 0.54)), Arg("roughness", 0.3)}, "metal");
		const NodeId felt = b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(tex)), Arg("roughness", 0.7)}, "felt");
		b.Outputs().surface = B::Out(b.Mix(B::Out(metal), B::Out(felt), m, mode, "mix"));
		return b.Build();
	}

	void TestEndpoints() {
		const CompileResult half = Compile(MixOf(0.5));
		const CompileResult third = Compile(MixOf(0.3));
		const CompileResult zero = Compile(MixOf(0.0));
		const CompileResult one = Compile(MixOf(1.0));
		Require(half.program->hash == third.program->hash, "an interior value edit changes the program");
		Require(zero.program->hash != half.program->hash && one.program->hash != half.program->hash && zero.program->hash != one.program->hash,
				"an endpoint that removes a closure does not change the program");
		Require(zero.program->surface.closures == 1 && zero.program->roles.empty(), "mix 0 keeps the felt or its texture");
		Require(one.program->surface.closures == 1 && one.program->roles.size() == 1, "mix 1 keeps the metal");
		Require(half.program->surface.closures == 2 && half.program->surface.mixes == 1, "mix 0.5's shape");
		Require(zero.program->statistics.endpoints >= 1, "the endpoint is not counted");
		for (const auto &[m, r] : {std::pair{0.5, &half}, std::pair{0.0, &zero}, std::pair{1.0, &one}}) {
			RequireEquivalent(MixOf(m), *r, "mix " + std::to_string(m));
		}
		// Parameter-mode mixes keep their sides: the reference's parameter blend reads both.
		const MaterialGraph pz = MixOf(0.0, MixMode::Parameter);
		RequireEquivalent(pz, Compile(pz), "parameter mix 0");
		// A float mix whose dropped side is a texture: an endpoint. A dropped side of constants only: a slot (no new program).
		const auto valueMix = [](double m, bool texture) {
			B b("vmix");
			const Port other = texture ? B::Out(b.Node("image", BaseType::Float, {Arg("file", Value::Filename("r.png"))}, "rt")) : b.Float(0.8);
			const NodeId mixed = b.Node("mix", BaseType::Float, {Arg("bg", 0.2), Arg("fg", other), Arg("mix", m)}, "vm");
			b.Outputs().surface = B::Out(b.Closure("br_slab", {Arg("roughness", B::Out(mixed))}, "s"));
			return b.Build();
		};
		Require(Compile(valueMix(0.0, true)).program->hash != Compile(valueMix(0.4, true)).program->hash, "a value mix dropping a texture is not an endpoint");
		Require(Compile(valueMix(0.0, true)).program->roles.empty(), "the dropped texture keeps a role");
		Require(Compile(valueMix(0.0, false)).program->hash == Compile(valueMix(0.4, false)).program->hash, "a value mix of constants is an endpoint");
		for (double m : {0.0, 0.4, 1.0}) {
			for (bool t : {false, true}) {
				const MaterialGraph g = valueMix(m, t);
				RequireEquivalent(g, Compile(g), "value mix");
			}
		}
		// A zero weight removes its closure.
		const auto weighted = [](double w) {
			B b("weighted");
			const NodeId a = b.Closure("br_slab", {Arg("roughness", 0.4)}, "a");
			const NodeId c = b.Closure("br_slab", {Arg("roughness", 0.8)}, "c");
			b.Outputs().surface = B::Out(b.Layer(B::Out(b.Weight(B::Out(a), w)), B::Out(c), 1.0e-3));
			return b.Build();
		};
		Require(Compile(weighted(0.0)).program->surface.closures == 1, "weight 0 keeps its closure");
		Require(Compile(weighted(0.3)).program->hash == Compile(weighted(0.9)).program->hash, "a weight edit changes the program");
		RequireEquivalent(weighted(0.0), Compile(weighted(0.0)), "weight 0");
		RequireEquivalent(weighted(0.3), Compile(weighted(0.3)), "weight 0.3");
	}

	void TestMaskIdentity() {
		// N6: one mask read by two weights stays one value; two equal masks stay two. The programs differ, and each evaluates as
		// its source.
		const auto layered = [](bool shared, double w1, double w2) {
			B b(shared ? "shared" : "independent");
			const NodeId x = b.Closure("br_slab", {Arg("diffuse_albedo", Value::Color3(0.7, 0.2, 0.1)), Arg("roughness", 0.5)}, "x");
			const NodeId y = b.Closure("br_slab", {Arg("diffuse_albedo", Value::Color3(0.1, 0.3, 0.8)), Arg("roughness", 0.2)}, "y");
			NodeId root = kInvalid;
			if (shared) {
				const Port m = b.Float(w1);
				root = b.Layer(B::Out(b.Weight(B::Out(x), m)), B::Out(b.Weight(B::Out(y), m)), 1.0e-3);
			} else {
				root = b.Layer(B::Out(b.Weight(B::Out(x), w1)), B::Out(b.Weight(B::Out(y), w2)), 1.0e-3);
			}
			b.Outputs().surface = B::Out(root);
			b.Outputs().alphaMode = mg::AlphaMode::Blend;
			return b.Build();
		};
		const CompileResult s = Compile(layered(true, 0.5, 0.5));
		const CompileResult i = Compile(layered(false, 0.5, 0.5));
		Require(s.program->hash != i.program->hash, "a shared mask and two equal masks compile to one program");
		Require(s.program->Constants().slots.size() + 1 == i.program->Constants().slots.size(), "the shared mask is not one slot");
		RequireEquivalent(layered(true, 0.5, 0.5), s, "shared mask");
		RequireEquivalent(layered(false, 0.5, 0.5), i, "independent masks");
		RequireEquivalent(layered(false, 0.3, 0.6), Compile(layered(false, 0.3, 0.6)), "independent masks, different");
		// Two image nodes of one texture weighting two closures: one role (the sharing pattern is structure), but two masks (the
		// reference gives each node its own identity, so they are pinned apart).
		const auto texmask = [](const std::string &file2) {
			B b("texmask");
			const NodeId t = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("mask.png"))}, "t1");
			const NodeId t2 = b.Node("image", BaseType::Float, {Arg("file", Value::Filename(file2))}, "t2");
			const NodeId x = b.Closure("br_slab", {Arg("roughness", 0.5)}, "x");
			const NodeId y = b.Closure("br_slab", {Arg("roughness", 0.2)}, "y");
			b.Outputs().surface = B::Out(b.Layer(B::Out(b.Weight(B::Out(x), B::Out(t))), B::Out(b.Weight(B::Out(y), B::Out(t2))), 1.0e-3));
			return b.Build();
		};
		const MaterialGraph g = texmask("mask.png");
		const CompileResult r = Compile(g);
		Require(r.program->roles.size() == 1, "one texture, not one role");
		Require(r.program->surface.closures == 2, "the masks' closures");
		RequireEquivalent(g, r, "texture mask read twice");
		const MaterialGraph g2 = texmask("other.png");
		const CompileResult r2 = Compile(g2);
		Require(r2.program->roles.size() == 2 && r2.program->hash != r.program->hash, "sharing one texture does not change the program");
		Require(!RebuildInstance(*r.program, g2, Host()).has_value(), "RebuildInstance across a change in texture sharing");
		RequireEquivalent(g2, r2, "two mask textures");
	}

	void TestFunctions() {
		// A function called twice with different arguments, a dot node, and a constant expression that folds.
		B fb;
		const Port x = fb.Parameter("x", {BaseType::Float, Space::None}, Value::Float(0.0));
		const Port k = fb.Parameter("k", {BaseType::Float, Space::None}, Value::Float(2.0));
		const NodeId sq = fb.Node("multiply", BaseType::Float, {Arg("in1", x), Arg("in2", x)});
		const NodeId scaled = fb.Node("multiply", BaseType::Float, {Arg("in1", B::Out(sq)), Arg("in2", k)});
		const NodeId through = fb.Node("dot", BaseType::Float, {Arg("in", B::Out(scaled))});
		B b("functions");
		const uint32_t fn = b.AddFunction("ND_scaled_square", "scaled_square", std::move(fb), {{"out", B::Out(through)}});
		const NodeId t = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("height.png"))}, "h");
		const NodeId c1 = b.Call(fn, {Arg("x", B::Out(t)), Arg("k", 0.5)}, "c1");
		const NodeId folded = b.Node("add", BaseType::Float, {Arg("in1", 0.25), Arg("in2", 0.25)}, "folded");
		const NodeId c2 = b.Call(fn, {Arg("x", B::Out(folded)), Arg("k", 0.8)}, "c2");
		const NodeId s = b.Closure("br_slab", {Arg("roughness", B::Out(c1)), Arg("diffuse_roughness", B::Out(c2))}, "s");
		b.Outputs().surface = B::Out(s);
		const MaterialGraph g = b.Build();
		const CompileResult r = Compile(g);
		Require(r.program->statistics.inlinedCalls == 2 && r.functions.size() == 1, "two calls of one function");
		for (const Node &n : r.program->canonical.body.nodes) {
			Require(n.cls != NodeClass::Call && n.cls != NodeClass::Parameter, "a call or parameter survives inlining");
		}
		RequireEquivalent(g, r, "functions");
	}

	// A function body's literals are the function's definition: static, not material constants. Only the call's arguments are
	// slots. A slab whose f90 is left at the default then stays simple (SurfaceShape::maySimple).
	MaterialGraph BodyLiteralMember(double x) {
		B fb;
		const Port xp = fb.Parameter("x", {BaseType::Float, Space::None}, Value::Float(0.5));
		const NodeId scaled = fb.Node("multiply", BaseType::Float, {Arg("in1", xp), Arg("in2", 0.7)}, "scaled");
		const NodeId s = fb.Closure("br_slab", {Arg("roughness", B::Out(scaled)), Arg("diffuse_roughness", 0.25)}, "s");
		B b("body_literals");
		const uint32_t fn = b.AddFunction("ND_body_literals", "body_literals", std::move(fb), {{"out", B::Out(s)}});
		b.Outputs().surface = B::Out(b.Call(fn, {Arg("x", x)}, "c"));
		return b.Build();
	}

	void TestFunctionBodyLiterals() {
		const MaterialGraph g = BodyLiteralMember(0.4);
		const CompileResult r = Compile(g);
		const Program &p = *r.program;
		const std::vector<ConstantSlot> &slots = p.Constants().slots;
		Require(slots.size() == 1 && p.Constants().size == 16, "only the call's argument is a material constant\n" + DescribeProgram(p));
		Require(p.surface.maySimple, "a body slab with the default f90 is simple\n" + DescribeProgram(p));
		const CompileResult r2 = Compile(BodyLiteralMember(0.9));
		Require(r2.program->hash == p.hash, "an argument's value is not structure");
		const CompileResult again = Compile(p.canonical);
		Require(again.program->hash == p.hash && again.program->surface.maySimple, "the canonical graph recompiles to the same program");
		RequireEquivalent(g, r, "function-body literals");
	}

	// --- Slices ---

	void TestSlices() {
		B b("slices");
		const NodeId uv = b.Node("texcoord", BaseType::Vector2, {}, "uv");
		const NodeId mask = b.Node("image", BaseType::Color4, {Arg("file", Value::Filename("leaf.png")), Arg("texcoord", B::Out(uv))}, "leaf");
		const NodeId alpha = b.Node("extract", BaseType::Float, {Arg("in", B::Out(mask)), Arg("index", Value::Integer(3))}, "alpha");
		const NodeId pos = b.Node("position", BaseType::Vector3, {Arg("space", Value::String("object"))}, "pos");
		const NodeId py = b.Node("extract", BaseType::Float, {Arg("in", B::Out(pos)), Arg("index", Value::Integer(1))}, "py");
		const NodeId disp = b.Node("multiply", BaseType::Float, {Arg("in1", B::Out(py)), Arg("in2", 0.02)}, "disp");
		const NodeId n = b.Node("normal", BaseType::Vector3, {Arg("space", Value::String("world"))}, "n");
		const NodeId ao = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("ao.png"))}, "ao");
		const auto channel = [&](int32_t c) { return B::Out(b.Node("extract", BaseType::Float, {Arg("in", B::Out(mask)), Arg("index", Value::Integer(c))})); };
		const NodeId rgb = b.Node("combine3", BaseType::Color3, {Arg("in1", channel(0)), Arg("in2", channel(1)), Arg("in3", channel(2))}, "rgb");
		const NodeId s = b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(rgb)), Arg("normal", B::Out(n))}, "s");
		b.Outputs().surface = B::Out(s);
		b.Outputs().coverage = B::Out(alpha);
		b.Outputs().alphaMode = mg::AlphaMode::Mask;
		b.Outputs().alphaCutoff = b.Float(0.5);
		b.Outputs().displacement = B::Out(disp);
		b.Outputs().occlusion = B::Out(ao);
		b.Outputs().blend.push_back({"height", B::Out(py)});
		const MaterialGraph g = b.Build();
		const CompileResult r = Compile(g);
		const Program &p = *r.program;
		const ProgramSlice *surface = p.FindSlice("surface");
		const ProgramSlice *coverage = p.FindSlice("coverage");
		const ProgramSlice *displacement = p.FindSlice("displacement");
		const ProgramSlice *occlusion = p.FindSlice("occlusion");
		const ProgramSlice *height = p.FindSlice("blend.height");
		Require(surface && coverage && displacement && occlusion && height, "a slice is missing\n" + DescribeProgram(p));
		Require(surface->present && coverage->present && displacement->present && occlusion->present && height->present, "a slice is not present");
		const uint32_t cb = coverage->requirements.bits;
		Require((cb & kRequireTexcoord) && (cb & kRequireGradients) && !(cb & kRequirePosition) && !(cb & kRequireNormal),
				"the coverage slice's requirements\n" + DescribeProgram(p));
		Require(coverage->roles.size() == 1 && coverage->samples == 1, "the coverage slice reads one texture");
		const uint32_t db = displacement->requirements.bits;
		Require((db & kRequirePosition) && !(db & kRequireTexcoord) && displacement->roles.empty(),
				"the displacement slice's requirements\n" + DescribeProgram(p));
		Require((surface->requirements.bits & kRequireNormal) && (surface->requirements.bits & kRequireTexcoord), "the surface slice's requirements");
		Require(occlusion->roles.size() == 1 && !(occlusion->requirements.bits & kRequirePosition), "the occlusion slice");
		Require((height->requirements.bits & kRequirePosition) && height->roles.empty(), "the blend slice");
		Require(p.roles.size() == 2, "leaf and ao: two roles");
		Require(p.coverage.cls == CoverageClass::Canonical && p.coverage.channel == 3 && !p.coverage.transformed && !p.coverage.factor,
				"the leaf's coverage class");
		RequireEquivalent(g, r, "slices");
	}

	// --- Coverage classes ---

	MaterialGraph CoverageGraph(const std::string &which) {
		B b("coverage_" + which);
		const NodeId s = b.Closure("br_slab", {Arg("roughness", 0.5)}, "s");
		b.Outputs().surface = B::Out(s);
		b.Outputs().alphaMode = mg::AlphaMode::Mask;
		b.Outputs().alphaCutoff = b.Float(0.5);
		const NodeId uv = b.Node("texcoord", BaseType::Vector2, {}, "uv");
		if (which == "opaque_mode") {
			b.Outputs().alphaMode = mg::AlphaMode::Opaque;
			b.Outputs().coverage = B::Out(b.Node("image", BaseType::Float, {Arg("file", Value::Filename("a.png"))}, "a"));
		} else if (which == "closure") {
			// Mask mode, nothing reduces coverage.
		} else if (which == "factor") {
			const NodeId t = b.Node("image", BaseType::Color4, {Arg("file", Value::Filename("a.png")), Arg("texcoord", B::Out(uv))}, "a");
			const NodeId ch = b.Node("extract", BaseType::Float, {Arg("in", B::Out(t)), Arg("index", Value::Integer(3))}, "ch");
			b.Outputs().coverage = B::Out(b.Node("multiply", BaseType::Float, {Arg("in1", B::Out(ch)), Arg("in2", 0.8)}, "f"));
		} else if (which == "dynamic_transform") {
			const NodeId scale = b.External("material.uvScale", {BaseType::Vector2, Space::None}, Value::Vector2(1.0, 1.0));
			const NodeId tuv = b.Node("multiply", BaseType::Vector2, {Arg("in1", B::Out(uv)), Arg("in2", B::Out(scale))}, "tuv");
			const NodeId ouv = b.Node("add", BaseType::Vector2, {Arg("in1", B::Out(tuv)), Arg("in2", Value::Vector2(0.1, 0.2))}, "ouv");
			b.Outputs().coverage = B::Out(b.Node("image", BaseType::Float, {Arg("file", Value::Filename("a.png")), Arg("texcoord", B::Out(ouv))}, "a"));
		} else if (which == "uniform_weight") {
			b.Outputs().surface = B::Out(b.Weight(B::Out(s), 0.6));
		} else if (which == "per_frame") {
			const NodeId fade = b.External("material.fade", {BaseType::Float, Space::None}, Value::Float(1.0));
			b.Outputs().surface = B::Out(b.Weight(B::Out(s), B::Out(fade)));
		} else if (which == "two_textures") {
			const NodeId t1 = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("a.png"))}, "a");
			const NodeId t2 = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("bb.png"))}, "b");
			b.Outputs().coverage = B::Out(b.Node("multiply", BaseType::Float, {Arg("in1", B::Out(t1)), Arg("in2", B::Out(t2))}, "m"));
		} else if (which == "noise") {
			b.Outputs().coverage = B::Out(b.Node("noise2d", BaseType::Float, {Arg("texcoord", B::Out(uv))}, "n"));
		} else if (which == "noise_field") {
			// Noise around the cutoff at six cells per unit: the mask test's field.
			const NodeId scaled = b.Node("multiply", BaseType::Vector2, {Arg("in1", B::Out(uv)), Arg("in2", Value::Vector2(6.0, 6.0))}, "suv");
			b.Outputs().coverage = B::Out(b.Node("noise2d", BaseType::Float, {Arg("texcoord", B::Out(scaled)), Arg("pivot", 0.5)}, "n"));
		} else if (which == "position") {
			const NodeId pos = b.Node("position", BaseType::Vector3, {Arg("space", Value::String("object"))}, "pos");
			b.Outputs().coverage = B::Out(b.Node("extract", BaseType::Float, {Arg("in", B::Out(pos)), Arg("index", Value::Integer(0))}, "px"));
		} else if (which == "time") {
			const NodeId t = b.Node("time", BaseType::Float, {}, "t");
			b.Outputs().coverage = B::Out(b.Node("sin", BaseType::Float, {Arg("in", B::Out(t))}, "st"));
		} else if (which == "uv1") {
			const NodeId uv1 = b.Node("texcoord", BaseType::Vector2, {Arg("index", Value::Integer(1))}, "uv1");
			b.Outputs().coverage = B::Out(b.Node("image", BaseType::Float, {Arg("file", Value::Filename("a.png")), Arg("texcoord", B::Out(uv1))}, "a"));
		} else if (which == "texture_mix") {
			// Two closures mixed by a texture: the root coverage is not one weight, but it is UV-space.
			const NodeId t = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("a.png"))}, "a");
			const NodeId s2 = b.Closure("br_slab", {Arg("roughness", 0.2)}, "s2");
			b.Outputs().surface = B::Out(b.Mix(B::Out(b.Weight(B::Out(s), B::Out(t))), B::Out(b.Weight(B::Out(s2), 0.5)), 0.5));
		}
		return b.Build();
	}

	void TestCoverageClasses() {
		const struct {
			const char *graph;
			CoverageClass cls;
		} cases[] = {
			{"opaque_mode", CoverageClass::Opaque},
			{"closure", CoverageClass::Opaque},
			{"factor", CoverageClass::Canonical},
			{"dynamic_transform", CoverageClass::Canonical},
			{"uniform_weight", CoverageClass::Canonical},
			{"per_frame", CoverageClass::Canonical},
			{"uv1", CoverageClass::Canonical},
			{"two_textures", CoverageClass::Bakeable},
			{"noise", CoverageClass::Bakeable},
			{"noise_field", CoverageClass::Bakeable},
			{"texture_mix", CoverageClass::Bakeable},
			{"position", CoverageClass::Programmable},
			{"time", CoverageClass::Programmable},
		};
		for (const auto &c : cases) {
			const MaterialGraph g = CoverageGraph(c.graph);
			const CompileResult r = Compile(g);
			Require(r.program->coverage.cls == c.cls, std::string(c.graph) + ": coverage class " + CoverageClassName(r.program->coverage.cls) + ", expected " +
														  CoverageClassName(c.cls) + "\n" + DescribeProgram(*r.program));
			RequireEquivalent(g, r, c.graph);
		}
		const CompileResult f = Compile(CoverageGraph("factor"));
		Require(f.program->coverage.channel == 3 && f.program->coverage.factor && f.program->coverage.role == 0 && f.program->coverage.uvSet == 0,
				"factor's details");
		const CompileResult d = Compile(CoverageGraph("dynamic_transform"));
		Require(d.program->coverage.transformed && (d.program->coverage.constantClasses & (1u << uint32_t(ConstantClass::PerFrameDynamic))),
				"the dynamic transform's details");
		Require(Compile(CoverageGraph("per_frame")).program->coverage.constantClasses & (1u << uint32_t(ConstantClass::PerFrameDynamic)), "per-frame factor");
		Require(Compile(CoverageGraph("uv1")).program->coverage.uvSet == 1, "uv1's set");
	}

	// Class 2 baked into a mask (MaterialCoverage.h BakeCoverageMask, Materials_Overhaul_Plan.md OP6.2b): the mask's test, as a
	// linear sampler reads it, against the programmable twin (the reference's coverage of the source graph) at points off the
	// texel grid. A point may test differently only within one texel of the twin's cutoff boundary.
	void TestCoverageMasks() {
		// Texels periodic in the unit square whose products cross the cutoff, by file.
		const TexelFixture texels = [](const TextureQuery &q) -> std::optional<std::array<double, 4>> {
			const double k = 0.173 * static_cast<double>(q.file.size()), tau = 6.28318530717958648;
			std::array<double, 4> t{};
			for (uint32_t c = 0; c < 4u; ++c) {
				t[c] = 0.5 + 0.5 * std::sin(tau * ((1.0 + c % 2u) * q.uv[0] + (2.0 - c % 2u) * q.uv[1] + k + 0.25 * c));
			}
			return t;
		};
		for (const char *which : {"two_textures", "noise_field", "texture_mix", "factor"}) {
			const MaterialGraph g = CoverageGraph(which);
			const CompileResult r = Compile(g);
			const auto start = std::chrono::steady_clock::now();
			const CoverageMask mask = BakeCoverageMask(*r.program, r.instance, Host(), texels, {128u, 96u});
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			Require(mask.ok, std::string(which) + ": no mask: " + mask.reason);
			Require(mask.row.test && mask.row.cls == CoverageClass::Canonical && mask.row.reads.size() == 1 &&
						mask.row.reads[0].role == kCoverageMaskRole && mask.row.uvSet == 0 && std::abs(mask.row.cutoff - 0.5) < 1e-12,
					std::string(which) + ": the mask's row");
			const LinkResult link = Link(g, Host());
			const auto twin = [&](double u, double v) {
				ReferenceInputs in = Inputs();
				in.sample.values["uv0"] = Value::Vector2(u, 1.0 - v); // MaterialX space
				in.texels = texels;
				MaterialReference reference(g, link, std::move(in));
				return reference.EvaluateMaterial().coverage;
			};
			const double low = mask.wrap ? -0.75 : 0.0, span = mask.wrap ? 2.5 : 1.0;
			uint32_t seed = 12345u, differ = 0u, points = 0u, covered = 0u;
			bool caught = false;
			const auto next = [&seed] {
				seed = seed * 1664525u + 1013904223u;
				return (seed >> 8) / double(1u << 24);
			};
			const double tu = 1.0 / mask.width, tv = 1.0 / mask.height;
			for (; points < 3000u; ++points) {
				const double u = low + span * next(), v = low + span * next();
				const bool expected = twin(u, v) >= mask.row.cutoff;
				covered += expected ? 1u : 0u;
				const double sampled = EvaluateCoverageRow(mask.row, {u, v}, [&](uint32_t role, std::array<double, 2> t) {
					Require(role == kCoverageMaskRole, "the mask row reads the mask");
					const double m = SampleCoverageMask(mask, t);
					return std::array<double, 4>{m, m, m, m};
				});
				const auto nearBoundary = [&] {
					for (int dy = -1; dy <= 1; ++dy) {
						for (int dx = -1; dx <= 1; ++dx) {
							if ((dx != 0 || dy != 0) && (twin(u + dx * tu, v + dy * tv) >= mask.row.cutoff) != expected) return true;
						}
					}
					return false;
				};
				// The check's own control: the mask read three texels off must fail it somewhere.
				const double shifted = SampleCoverageMask(mask, {u + 3.0 * tu, v + 3.0 * tv});
				if (!caught && (shifted >= mask.row.cutoff) != expected && !nearBoundary()) caught = true;
				if ((sampled >= mask.row.cutoff) == expected) {
					continue;
				}
				++differ;
				Require(nearBoundary(), std::string(which) + ": the mask tests differently at (" + std::to_string(u) + ", " + std::to_string(v) +
									  ") more than one texel from the twin's boundary");
			}
			std::printf("  %-12s mask %ux%u %s in %.1f ms: %u of %u points covered, %u differ, all within one texel of the boundary\n", which,
						mask.width, mask.height, mask.wrap ? "wrap" : "clamp", ms, covered, points, differ);
			Require(caught, std::string(which) + ": a mask three texels off passes the check");
			Require(covered > points / 10u && covered < points - points / 10u, std::string(which) + ": the twin's coverage does not cross the cutoff");
		}
		// Not bakeable: per-frame and non-UV inputs (class 3), a constant, opaque.
		for (const char *which : {"time", "position", "uniform_weight", "opaque_mode"}) {
			const CompileResult r = Compile(CoverageGraph(which));
			const CoverageMask mask = BakeCoverageMask(*r.program, r.instance, Host(), texels, {16u, 16u});
			Require(!mask.ok && !mask.reason.empty(), std::string(which) + ": baked a mask");
		}
	}

	// --- Dynamic values and slot classes ---

	void TestSlotClasses() {
		B b("classes");
		const NodeId tint = b.External("instance.tint", {BaseType::Color3, Space::None}, Value::Color3(1, 1, 1));
		const NodeId fade = b.External("material.fade", {BaseType::Float, Space::None}, Value::Float(1.0));
		const NodeId albedo = b.Node("multiply", BaseType::Color3, {Arg("in1", B::Out(tint)), Arg("in2", Value::Color3(0.5, 0.4, 0.3))}, "albedo");
		const NodeId s = b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(albedo)), Arg("roughness", B::Out(fade)), Arg("diffuse_roughness", 0.25)}, "s");
		b.Outputs().surface = B::Out(s);
		const MaterialGraph g = b.Build();
		const CompileResult r = Compile(g);
		const Program &p = *r.program;
		Require(p.Constants(ConstantClass::PerInstance).slots.size() == 1 && p.Constants(ConstantClass::PerInstance).slots[0].name == "instance.tint",
				"the per-instance slot\n" + DescribeProgram(p));
		Require(p.Constants(ConstantClass::PerFrameDynamic).slots.size() == 1 && p.Constants(ConstantClass::PerFrameDynamic).slots[0].name == "material.fade",
				"the per-frame slot");
		Require(p.Constants().size % 16 == 0 && !p.Constants().slots.empty(), "the material block");
		RequireEquivalent(g, r, "slot classes");
	}

	// --- Families ---

	MaterialGraph FamilyMember(const std::string &normalFile, const std::string &albedoFile, double rough) {
		B fb;
		const Port albedo = fb.Parameter("albedo_file", {BaseType::Filename, Space::None}, Value::Filename(""), true);
		const Port normal = fb.Parameter("detail_file", {BaseType::Filename, Space::None}, Value::Filename(""), true);
		const Port r = fb.Parameter("roughness", {BaseType::Float, Space::None}, Value::Float(0.5));
		const NodeId at = fb.Node("image", BaseType::Color3, {Arg("file", albedo)}, "albedo_tex");
		const NodeId dt = fb.Node("image", BaseType::Float, {Arg("file", normal)}, "detail_tex");
		const NodeId rr = fb.Node("multiply", BaseType::Float, {Arg("in1", r), Arg("in2", B::Out(dt))}, "rr");
		const NodeId s = fb.Closure("br_slab", {Arg("diffuse_albedo", B::Out(at)), Arg("roughness", B::Out(rr))}, "s");
		B b("member");
		const uint32_t fn = b.AddFunction("ND_lib_surface", "lib_surface", std::move(fb), {{"out", B::Out(s)}});
		b.Outputs().surface =
			B::Out(b.Call(fn, {Arg("albedo_file", Value::Filename(albedoFile)), Arg("detail_file", Value::Filename(normalFile)), Arg("roughness", rough)}));
		return b.Build();
	}

	void TestFamilies() {
		CompileOptions options;
		FamilySpec spec;
		spec.function = "ND_lib_surface";
		spec.optional.push_back({"albedo_file", Value::Filename(""), {1.0, 1.0, 1.0, 1.0}});
		spec.optional.push_back({"detail_file", Value::Filename(""), {1.0, 1.0, 1.0, 1.0}});
		options.families.push_back(spec);
		const MaterialGraph full = FamilyMember("detail.png", "albedo.png", 0.4);
		const MaterialGraph noDetail = FamilyMember("", "albedo.png", 0.4);
		const MaterialGraph none = FamilyMember("", "", 0.7);
		const CompileResult rf = Compile(full, options);
		const CompileResult rd = Compile(noDetail, options);
		const CompileResult rn = Compile(none, options);
		for (const CompileResult *r : {&rf, &rd, &rn}) {
			Require(r->program->family.valid, "not in the family\n" + DescribeProgram(*r->program) + FormatDiagnostics(r->diagnostics));
			Require(r->program->family.id == rf.program->family.id, "one family, several ids");
			Require(r->program->family.maximal == rf.program->hash, "the maximal program is not the full member's");
			Require(r->instance.familyBlock.size() == rf.program->family.blockSize && r->instance.familyBindings.size() == rf.program->roles.size(),
					"the family block or bindings");
		}
		Require(rf.program->family.presentMask == 3 && rd.program->family.presentMask == 1 && rn.program->family.presentMask == 0, "present masks");
		Require(rd.program->hash != rf.program->hash && rn.program->hash != rd.program->hash, "absent inputs do not specialise");
		Require(rd.program->roles.size() == 1 && rn.program->roles.empty(), "an absent texture keeps a role");
		// The absent texture in the family's binding table is the neutral texel.
		Require(rd.instance.familyBindings[rd.program->family.roleCount - 1].neutral || rd.instance.familyBindings[0].neutral, "no neutral binding");
		// The family layout: every member's slot sits where the maximal program's slot of the same source sits.
		Require(rd.program->Constants().size <= rf.program->Constants().size, "a member's block is larger than the family's");
		RequireEquivalent(full, rf, "family full");
		RequireEquivalent(noDetail, rd, "family without detail");
		RequireEquivalent(none, rn, "family without textures");
		// Without the spec: no family; the empty filenames are bindings (no specialisation).
		const CompileResult plain = Compile(noDetail);
		Require(!plain.program->family.valid && plain.program->hash == Compile(full).program->hash, "without a family spec, an empty filename specialises");
	}

	// --- Generated code ---

	// Fused branches (Materials_Codegen.md §3 "Conditionals"): two lazy conditionals on the same condition share one branch; a
	// third on that condition whose side reads the first's value cannot join it and keeps its own.
	void TestFusedBranches() {
		B b("fused");
		const Port uv = b.Geomprop("UV0");
		const NodeId x = b.Node("extract", BaseType::Float, {Arg("in", uv), Arg("index", Value::Integer(0))});
		const NodeId y = b.Node("extract", BaseType::Float, {Arg("in", uv), Arg("index", Value::Integer(1))}); // a literal would be a parameter each
		const NodeId ta = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("a.png")), Arg("texcoord", uv)});
		const NodeId tb = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("b.png")), Arg("texcoord", uv)});
		const NodeId tc = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("c.png")), Arg("texcoord", uv)});
		const NodeId c1 = b.Node("ifgreater", BaseType::Color3,
								 {Arg("value1", B::Out(x)), Arg("value2", B::Out(y)), Arg("in1", B::Out(ta)), Arg("in2", Value::Color3(0.0, 0.0, 0.0))});
		const NodeId c2 = b.Node("ifgreater", BaseType::Float, {Arg("value1", B::Out(x)), Arg("value2", B::Out(y)), Arg("in1", B::Out(tb)), Arg("in2", 0.25)});
		const NodeId tinted = b.Node("multiply", BaseType::Color3, {Arg("in1", B::Out(tc)), Arg("in2", B::Out(c1))});
		const NodeId c3 = b.Node("ifgreater", BaseType::Color3,
								 {Arg("value1", B::Out(x)), Arg("value2", B::Out(y)), Arg("in1", B::Out(tinted)), Arg("in2", Value::Color3(0.0, 0.0, 0.0))});
		const NodeId albedo = b.Node("add", BaseType::Color3, {Arg("in1", B::Out(c3)), Arg("in2", B::Out(c1))});
		b.Outputs().surface = B::Out(b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(albedo)), Arg("roughness", B::Out(c2))}));
		const MaterialGraph g = b.Build();
		const CompileResult r = Compile(g);
		RequireEquivalent(g, r, "fused branches");
		const GeneratedProgram hlsl = GenerateProgramHlsl(*r.program, Host());
		Require(hlsl.ok, "fused branches: no HLSL:\n" + FormatDiagnostics(hlsl.diagnostics));
		size_t branches = 0;
		for (size_t at = hlsl.source.find("[branch] if"); at != std::string::npos; at = hlsl.source.find("[branch] if", at + 1)) {
			++branches;
		}
		Require(branches == 2, "fused branches: two branches, one fused and one dependent (" + std::to_string(branches) + ")\n" + hlsl.source);
	}

	// --- Validation and diagnostics ---

	void TestInvalid() {
		B b("invalid");
		const NodeId s = b.Closure("br_slab", {Arg("roughness", 0.5)}, "s");
		b.Outputs().surface = B::Out(s);
		b.Outputs().displacement = B::Out(s); // a surface where a float belongs
		const CompileResult r = CompileMaterial(b.Build(), Host());
		Require(!r.Ok() && HasErrors(r.diagnostics), "an invalid graph compiles");
	}

	// --- Custom surface nodes (OP7.2) ---

	CustomNodeDef StripesDef(CustomSurfaceShape shape, bool ownFile = true) {
		CustomNodeDef d;
		d.name = "ND_test_stripes";
		d.node = "test_stripes";
		d.inputs = {{"position", {BaseType::Vector3, Space::None}, Value::Vector3(0.0, 0.0, 0.0), false, "Pworld"},
					{"scale", {BaseType::Float, Space::None}, Value::Float(4.0), false, {}}};
		d.outputs = {{"out", {BaseType::Surface, Space::None}, {}}};
		if (ownFile) {
			d.hlslFile = "TestShaders/stripes.hlsli";
			d.hlslFunction = "TestStripes";
		}
		d.derivative = DerivativeRule::Passthrough;
		d.derivativeInput = "position";
		d.surface = std::move(shape);
		return d;
	}
	CustomSurfaceShape OneSlab(bool glint) { return CustomSurfaceShape{{DeclaredClosure{ClosureKind::Slab, glint}}}; }

	// The node alone (mix < 0), or in an exact Mix with a graph slab at `mix`.
	MaterialGraph CustomSurfaceGraph(const CustomNodeDef &def, double mix) {
		B b("custom_surface");
		const uint32_t d = b.AddCustomDef(def);
		const NodeId node = b.Custom(d, {Arg("position", b.Geomprop("Pworld")), Arg("scale", 6.0)}, "stripes");
		if (mix < 0.0) {
			b.Outputs().surface = B::Out(node);
		} else {
			const NodeId rock = b.Closure("br_slab", {Arg("diffuse_albedo", Value::Color3(0.6, 0.55, 0.5)), Arg("roughness", 0.6)}, "rock");
			b.Outputs().surface = B::Out(b.Mix(B::Out(rock), B::Out(node), mix, MixMode::Exact, "mix"));
		}
		return b.Build();
	}

	size_t Count(const std::string &text, const std::string &what) {
		size_t n = 0;
		for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) {
			++n;
		}
		return n;
	}

	void TestCustomSurfaces() {
		// The declared shape: one Slab, its glint counted; never the simple pixel (its own normal and F90).
		const CompileResult plain = Compile(CustomSurfaceGraph(StripesDef(OneSlab(false)), -1.0));
		const CompileResult glint = Compile(CustomSurfaceGraph(StripesDef(OneSlab(true)), -1.0));
		const SurfaceShape &a = plain.program->surface, &g = glint.program->surface;
		Require(a.closures == 1 && a.customSurfaces == 1 && a.glints == 0 && a.kinds == 1u && !a.maySimple && a.extraBases == 0,
				"the node alone: one Slab, no glint, not simple\n" + DescribeProgram(*plain.program));
		Require(g.closures == 1 && g.glints == 1 && !g.maySimple && g.recordBytes == a.recordBytes + 16,
				"the glint shape: one glint and its record words\n" + DescribeProgram(*glint.program));
		Require(plain.program->coverage.cls == CoverageClass::Opaque, "a custom surface node has coverage 1 (no coverage slice)");
		Require(plain.program->fitted && glint.program->fitted && glint.program->fitShape.closures.size() == 1 &&
					glint.program->fitShape.closures[0].extensions.Has(ExtensionKind::Glint) && plain.program->fitShape.closures[0].extensions.Empty(),
				"the fit's shape takes the declared glint");
		// Identity: the declared shape is the node's.
		Require(plain.program->hash != glint.program->hash, "the shape does not enter the program's identity");
		RequireEquivalent(CustomSurfaceGraph(StripesDef(OneSlab(false)), -1.0), plain, "custom surface alone");

		// In a Mix with a graph slab: two closures, two normals.
		const CompileResult mixed = Compile(CustomSurfaceGraph(StripesDef(OneSlab(true)), 0.5));
		const SurfaceShape &m = mixed.program->surface;
		Require(m.closures == 2 && m.mixes == 1 && m.glints == 1 && m.extraBases == 1 && !m.maySimple && mixed.program->coverage.cls == CoverageClass::Opaque,
				"the node in a Mix\n" + DescribeProgram(*mixed.program));

		// The generated call: once, in the surface slice (no coverage slice); its position as a dual (passthrough); the glint
		// cleared only when the shape has none.
		for (const CompileResult *r : {&plain, &glint, &mixed}) {
			const GeneratedProgram hlsl = GenerateProgramHlsl(*r->program, Host());
			Require(hlsl.ok, "no HLSL for a custom surface node\n" + hlsl.source);
			Require(Count(hlsl.source, "TestStripes(s, ") == 1 && hlsl.source.find("#include \"TestShaders/stripes.hlsli\"") != std::string::npos,
					"the call or its include\n" + hlsl.source);
			const size_t call = hlsl.source.find("TestStripes(s, ");
			const std::string line = hlsl.source.substr(call, hlsl.source.find('\n', call) - call);
			Require(Count(line, ", ") == 5, "the call's arguments (s, position and its gradients, scale, the closure): " + line);
			const bool cleared = hlsl.source.find("flags &= ~(MATERIALS_CLOSURE_GLINT") != std::string::npos;
			Require(cleared == (r->program->surface.glints == 0), "the glint is cleared exactly when the shape has none\n" + hlsl.source);
			Require(hlsl.surface.closures.size() == r->program->surface.closures, "the generated form's closures");
		}

		// Refused shapes (W28): validation errors, so the material is its proxy.
		const auto refused = [&](CustomNodeDef def, const char *what) {
			const CompileResult r = CompileMaterial(CustomSurfaceGraph(def, 0.5), Host());
			bool shapeError = false;
			for (const Diagnostic &d : r.diagnostics) {
				shapeError |= d.code == DiagnosticCode::SurfaceShape && d.severity == Severity::Error;
			}
			Require(!r.Ok() && shapeError, std::string("a refused shape compiles: ") + what + "\n" + FormatDiagnostics(r.diagnostics));
		};
		refused(StripesDef(CustomSurfaceShape{}), "no shape");
		refused(StripesDef(CustomSurfaceShape{{DeclaredClosure{ClosureKind::Slab, false}, DeclaredClosure{ClosureKind::Slab, false}}}), "two slabs");
		refused(StripesDef(CustomSurfaceShape{{DeclaredClosure{ClosureKind::Fuzz, false}}}), "a fuzz");
		{
			CustomNodeDef twoOutputs = StripesDef(OneSlab(false));
			twoOutputs.outputs.push_back({"mask", {BaseType::Float, Space::None}, {}});
			refused(twoOutputs, "a surface and a value output");
		}
		Require(ParseSurfaceShape("slab") == OneSlab(false) && ParseSurfaceShape("slab+glint") == OneSlab(true) && !ParseSurfaceShape("slab+fuzz"),
				"ParseSurfaceShape");

		// A registered function provider implements it: bound like a value node's, its version in the identity.
		{
			const MaterialGraph g = CustomSurfaceGraph(StripesDef(OneSlab(false), false), -1.0);
			const auto withProvider = [&](uint32_t version) {
				ProviderRegistry r;
				RegisterHostProviders(r);
				ProviderRegistration fn;
				fn.name = "ND_test_stripes";
				fn.type = {BaseType::Surface, Space::None};
				fn.shape = ProviderShape::Function;
				fn.hlslFile = "TestShaders/providerStripes.hlsli";
				fn.hlslFunction = "ProviderStripes";
				fn.version = version;
				fn.requirements.bits = kRequirePosition;
				Require(r.Register(fn).empty(), "the surface function provider registers");
				CompileResult c = CompileMaterial(g, r);
				Require(c.Ok(), "a provider-implemented custom surface node does not compile:\n" + FormatDiagnostics(c.diagnostics));
				const GeneratedProgram hlsl = GenerateProgramHlsl(*c.program, r);
				Require(hlsl.ok && Count(hlsl.source, "ProviderStripes(s, ") == 1 &&
							hlsl.source.find("#include \"TestShaders/providerStripes.hlsli\"") != std::string::npos,
						"the provider's call\n" + hlsl.source);
				return c.program->hash;
			};
			Require(withProvider(1) != withProvider(2), "the provider's version does not enter the identity");
			Require(CompileMaterial(g, Host()).proxy, "an unimplemented custom surface node is not its proxy");
		}
	}

	struct TestCase {
		const char *name;
		void (*run)();
	};

	// The materials module's materialInputIds.hlsli is GenerateInputIdsHlsl's output (line endings aside), so hosts include the
	// ids instead of copying them; SLAB_WRITE_INPUT_IDS_HLSL=1 rewrites it.
	void TestInputIdsCurrent() {
		const char *path = SLAB_INPUT_IDS_HLSL_PATH;
		const std::string expected = GenerateInputIdsHlsl();
		const char *write = std::getenv("SLAB_WRITE_INPUT_IDS_HLSL");
		if (write && std::string(write) == "1") {
			std::ofstream out(path, std::ios::binary);
			out << expected;
			Require(bool(out), std::string("cannot write ") + path);
			std::printf("wrote %s\n", path);
			return;
		}
		std::ifstream in(path, std::ios::binary);
		Require(bool(in), std::string("cannot read ") + path);
		std::string actual((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		std::erase(actual, '\r');
		Require(actual == expected, std::string(path) + " differs from GenerateInputIdsHlsl: run MaterialCompilerTests with SLAB_WRITE_INPUT_IDS_HLSL=1");
	}

} // namespace

namespace {

	// A test-only Distribution extension (OP8.1; id 24, one unit): `amount` in word 1, payload p0.
	class TestAmountExtension final : public ExtensionKindModel {
	public:
		TestAmountExtension(uint32_t id, std::string_view name, uint32_t units) : m_id(id), m_name(name), m_units(units) {}
		ExtensionKind Id() const override { return static_cast<ExtensionKind>(m_id); }
		std::string_view Name() const override { return m_name; }
		std::string_view HlslType() const override { return "SlabExtensionTestAmount"; }
		std::string_view HlslInclude() const override { return "TestKinds/testAmount.hlsli"; }
		uint32_t Units() const override { return m_units; }
		std::vector<KindRecordInput> ParameterInputs() const override { return {{"amount", 1, false, {0.5, 0, 0, 0}}}; }
		KindWords Encode(std::span<const double> p) const override {
			KindWords w{};
			w[1] = std::bit_cast<uint32_t>(static_cast<float>(p.empty() ? 0.5 : p[0]));
			return w;
		}
		KindPayload PayloadOf(const KindWords &w) const override { return {std::bit_cast<float>(w[1]), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}; }
		std::vector<SurfaceExtension> ExampleExtensions() const override { return {}; }

	private:
		uint32_t m_id;
		std::string_view m_name;
		uint32_t m_units;
	};

	void RegisterTestExtensions() {
		static const TestAmountExtension one(24, "TEST_AMOUNT", 1), two(25, "TEST_WIDE", 2);
		static const bool once = [] {
			for (const TestAmountExtension *e : {&one, &two}) {
				RegisterExtensionKind(*e);
				RegisterExtensionSchema(RegisteredExtensionSchema(*e));
			}
			return true;
		}();
		(void)once;
	}

	MaterialGraph ExtendedMix(const char *extension, double amount, bool fuzzTop) {
		B b(std::string("extended ") + extension);
		const NodeId a = b.Closure("br_slab", {Arg("diffuse_albedo", Value::Color3(0.5, 0.4, 0.3)), Arg("roughness", 0.4)}, "a");
		const NodeId c = b.Closure("br_slab", {Arg("f0", Value::Color3(0.9, 0.8, 0.6)), Arg("roughness", 0.2)}, "c");
		NodeId inner = c;
		if (fuzzTop) {
			const NodeId fuzz = b.Closure("br_fuzz", {Arg("color", Value::Color3(0.9, 0.9, 0.9)), Arg("roughness", 0.5)}, "fuzz");
			inner = b.Layer(B::Out(fuzz), B::Out(c), 1.0e-3, 1.0, "fuzzed");
		}
		const NodeId tex = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("mask.png"))}, "mask");
		const NodeId mix = b.Mix(B::Out(a), B::Out(inner), B::Out(tex), MixMode::Exact, "mix");
		b.Outputs().surface = B::Out(b.Extension(extension, B::Out(mix), {Arg("amount", amount)}, "ext"));
		return b.Build();
	}

	// The built-in INTERIOR extension (OP10.4): br_ext_interior over a Slab compiles to one one-unit extension in the table, the
	// fit's shape carries it, and the program evaluates as the source.
	void TestInterior() {
		static const bool once = [] {
			RegisterExtensionKind(InteriorExtension());
			RegisterExtensionSchema(RegisteredExtensionSchema(InteriorExtension()));
			return true;
		}();
		(void)once;
		B b("interior");
		const NodeId slab = b.Closure("br_slab", {Arg("diffuse_albedo", Value::Color3(0.5, 0.4, 0.3)), Arg("roughness", 0.4)}, "slab");
		b.Outputs().surface = B::Out(b.Extension("br_ext_interior", B::Out(slab),
			{Arg("absorption", Value::Color3(0.5, 2.0, 8.0)), Arg("scattering", Value::Color3(30.0, 25.0, 12.0)), Arg("anisotropy", 0.8)}, "medium"));
		const MaterialGraph g = b.Build();
		const CompileResult r = Compile(g);
		const SurfaceShape &s = r.program->surface;
		Require(s.closures == 1 && s.extensions == 1 && s.extensionUnits == 1 && s.extensionTable,
				"an interior is one one-unit extension in the table\n" + DescribeProgram(*r.program));
		Require(r.program->fitShape.closures.size() == 1 && r.program->fitShape.closures[0].extensions.Has(static_cast<ExtensionKind>(kInteriorExtensionId)),
				"the fit's shape carries the interior");
		RequireEquivalent(g, r, "interior over a slab");
	}

	// Extension nodes (OP8.1): pushed to the closures, counted in the record, part of identity, evaluated as the source.
	void TestExtensions() {
		RegisterTestExtensions();
		const MaterialGraph g = ExtendedMix("br_ext_test_amount", 0.25, false);
		const CompileResult r = Compile(g);
		const MaterialGraph &cg = r.program->canonical;
		uint32_t extensionNodes = 0;
		for (NodeId id = 0; id < cg.body.nodes.size(); ++id) {
			const Node &n = cg.body.nodes[id];
			if (n.cls != NodeClass::Extension) {
				continue;
			}
			++extensionNodes;
			const Input &in = cg.body.inputs[n.firstInput];
			Require(in.source == InputSource::Connection && cg.body.nodes[in.port.node].cls == NodeClass::Closure,
					"an extension node in the canonical graph is over a closure\n" + DumpMaterialGraph(cg));
		}
		Require(extensionNodes == 2, "one extension node per closure\n" + DumpMaterialGraph(cg));
		const SurfaceShape &s = r.program->surface;
		// Two Slabs, one normal: the shape and fraction words (8), two Slab payloads (32), two one-unit extensions (32), the table (4).
		Require(s.closures == 2 && s.extensions == 2 && s.extensionUnits == 2 && s.extensionTable && s.glints == 0 && !s.maySimple,
				"the shape counts the extensions\n" + DescribeProgram(*r.program));
		Require(s.recordBytes == 4u * 2 + 32u + 32u + 4u, "record bytes: " + std::to_string(s.recordBytes));
		Require(r.program->fitted && r.program->fitShape.closures.size() == 2 && r.program->fitShape.closures[0].extensions.Size() == 1 &&
					r.program->fitShape.closures[1].extensions.Has(static_cast<ExtensionKind>(24)),
				"the fit's shape carries the extension on both closures");
		RequireEquivalent(g, r, "extension over a mix");

		// Identity: the parameter is a material constant (one program), the kind is structure.
		const CompileResult other = Compile(ExtendedMix("br_ext_test_amount", 0.75, false));
		Require(other.program->hash == r.program->hash, "the extension's parameter is a constant, not structure");
		const CompileResult wide = Compile(ExtendedMix("br_ext_test_wide", 0.25, false));
		Require(wide.program->hash != r.program->hash, "the extension's kind is structure");
		Require(wide.program->surface.extensionUnits == 4 && wide.program->surface.recordBytes == s.recordBytes + 32, "two units per wide extension");

		// A Fuzz under it: skipped with a warning; the rest extended.
		const CompileResult fuzz = Compile(ExtendedMix("br_ext_test_amount", 0.25, true));
		Require(fuzz.program->surface.closures == 3 && fuzz.program->surface.extensions == 2, "the Fuzz takes no Distribution extension");
		Require(std::any_of(fuzz.diagnostics.begin(), fuzz.diagnostics.end(),
							[](const Diagnostic &d) { return d.code == DiagnosticCode::Extension && d.severity == Severity::Warning; }),
				"a warning names the skipped extension\n" + FormatDiagnostics(fuzz.diagnostics));
		RequireEquivalent(ExtendedMix("br_ext_test_amount", 0.25, true), fuzz, "extension over a fuzz layer");

		// The HLSL (OP8.1b): each closure gets the kind and its parameter, the kernel encodes them (the program's
		// _EXTENSIONS define and kClosureExtensionComponents, one float per extension).
		const GeneratedProgram hlsl = GenerateProgramHlsl(*r.program, Host());
		Require(hlsl.ok, "the generator emits a registered extension\n" + FormatDiagnostics(hlsl.diagnostics));
		Require(hlsl.source.find(hlsl.ns + "_EXTENSIONS 1") != std::string::npos, "the program defines <ns>_EXTENSIONS");
		Require(hlsl.source.find("kClosureExtensionComponents[4] = { 1u, 0u, 1u, 0u }") != std::string::npos,
				"one parameter float per closure's extension\n" + hlsl.source);
		Require(hlsl.source.find("(24u << 2u) | 1u") != std::string::npos && hlsl.source.find("extensionParameters[0u * MATERIALS_EXTENSION_PARAMETER_VECTORS + 0u].x") != std::string::npos,
				"each closure carries the kind and its parameter\n" + hlsl.source);
		const GeneratedProgram plain = GenerateProgramHlsl(*Compile(ExtendedMix("br_ext_test_amount", 0.25, false)).program, Host());
		Require(plain.source == hlsl.source, "generation is deterministic");
	}

} // namespace

int main() {
	const TestCase tests[] = {
		{"layouts", TestLayouts},
		{"identity", TestIdentity},
		{"endpoints", TestEndpoints},
		{"mask identity", TestMaskIdentity},
		{"functions", TestFunctions},
		{"function body literals", TestFunctionBodyLiterals},
		{"slices", TestSlices},
		{"coverage classes", TestCoverageClasses},
		{"coverage masks", TestCoverageMasks},
		{"slot classes", TestSlotClasses},
		{"families", TestFamilies},
		{"fused branches", TestFusedBranches},
		{"invalid", TestInvalid},
		{"custom surfaces", TestCustomSurfaces},
		{"extensions", TestExtensions},
		{"interior", TestInterior},
		{"input ids current", TestInputIdsCurrent},
	};
	int failed = 0;
	for (const TestCase &t : tests) {
		try {
			t.run();
			std::printf("[pass] %s\n", t.name);
		} catch (const std::exception &e) {
			std::printf("[FAIL] %s: %s\n", t.name, e.what());
			++failed;
		}
	}
	std::printf("%d of %zu failed\n", failed, std::size(tests));
	return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
