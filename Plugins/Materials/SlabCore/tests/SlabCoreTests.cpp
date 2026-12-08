// SlabCore tests: graph building and folding, validation, program identity, and the reference model's physics (energy
// conservation, consistency between its closed-form and generically integrated albedos, reciprocity). No GPU.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabProgram.h"
#include "SlabCore/SlabReference.h"
#include "SlabCore/SlabStorage.h"
#include "SlabCore/SlabValidate.h"

using namespace slab;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	std::string Fmt(const char* format, double a, double b = 0.0, double c = 0.0, double d = 0.0) {
		char buffer[256];
		std::snprintf(buffer, sizeof(buffer), format, a, b, c, d);
		return buffer;
	}

	bool HasCode(const std::vector<Diagnostic>& diagnostics, DiagnosticCode code) {
		for (const Diagnostic& d : diagnostics) {
			if (d.code == code) {
				return true;
			}
		}
		return false;
	}

	// A textured slab: albedo = tint * texture, optionally coverage-weighted.
	SlabGraph MakeTexturedGraph(double tint, bool coverage) {
		SlabGraphBuilder b;
		const uint32_t tex = b.AddTexture({ "albedo.dds", 7, ColorSpace::Srgb, TextureUsage::Color });
		SlabDesc desc = b.DefaultSlabDesc();
		const ValueId tintId = b.Constant(tint, tint, tint);
		desc.diffuseAlbedo = b.Multiply(tintId, b.Texture(tex, 3));
		NodeId root = b.Slab(desc, "base");
		if (coverage) {
			root = b.Weight(root, b.Texture(tex, 1, { 3, 0, 0, 0 }), "alpha");
			b.SetVisibility({ AlphaMode::Mask, 0.5, true });
		}
		b.SetRoot(root);
		b.SetSource(0x1234, "textured");
		return b.Build();
	}

	void TestBuilderFolding() {
		SlabGraphBuilder b;
		const ValueId two = b.Constant(2.0);
		const ValueId three = b.Constant(3.0);
		const ValueId six = b.Multiply(two, three);
		Require(b.IsConstant(six, 6.0), "constant multiply folds");

		// A constant next to a texture is instance data: no folding by value.
		const uint32_t tex = b.AddTexture({ "t", 0, ColorSpace::Linear, TextureUsage::Scalar });
		const ValueId t = b.Texture(tex, 1);
		Require(b.Multiply(b.Constant(1.0), t) != t, "x * 1 stays a multiply");
		Require(!b.IsConstant(b.Multiply(b.Constant(0.0), t)), "x * 0 stays a multiply");
		const ValueId a = b.Constant(0.1, 0.2, 0.3);
		const ValueId c = b.Texture(tex, 3, { 0, 0, 0, 0 });
		Require(b.Lerp(a, c, b.Constant(0.0)) != a, "lerp with a constant factor stays a lerp");
		const ValueId folded = b.Lerp(a, b.Constant(1.0, 1.0, 1.0), b.Constant(0.5));
		Require(b.IsConstant(folded) && std::abs(b.Graph().values[folded].constant[2] - 0.65) < 1e-12, "constant lerp folds");
		Require(b.IsConstant(b.OneMinus(b.Constant(0.25)), 0.75), "one_minus folds");

		// Build drops the values only folded constants referenced.
		SlabGraphBuilder g;
		SlabDesc desc = g.DefaultSlabDesc();
		desc.diffuseAlbedo = g.Multiply(g.Constant(0.5, 0.5, 0.5), g.Constant(0.5));
		g.SetRoot(g.Slab(desc));
		const SlabGraph built = g.Build();
		Require(built.values.size() == 6, "orphaned constants are dropped (" + std::to_string(built.values.size()) + " values)");
		Require(!HasErrors(Validate(built)), "compacted graph validates");
		Require(EvaluateValue(built, built.slabs[0].diffuseAlbedo, {})[0] == 0.25, "references are remapped");
	}

	void TestValidation() {
		const SlabGraph good = MakeTexturedGraph(0.5, true);
		const std::vector<Diagnostic> ok = Validate(good);
		Require(!HasErrors(ok), "valid graph has no errors:\n" + FormatDiagnostics(good, ok));

		// A registered closure kind lies only on the base (closure 0's extension, P5b.5): under Weights and Layer bottoms.
		{
			const ClosureKind registered = static_cast<ClosureKind>(kFirstRegisteredKindId);
			const auto build = [&](bool kindOnBase, bool kindOnCoat, bool mixAbove) {
				SlabGraphBuilder b;
				SlabDesc baseDesc = b.DefaultSlabDesc();
				SlabDesc coatDesc = b.DefaultSlabDesc();
				if (kindOnBase) baseDesc.kind = registered;
				if (kindOnCoat) coatDesc.kind = registered;
				NodeId base = b.Slab(baseDesc);
				if (mixAbove) base = b.Mix(base, b.Slab(b.DefaultSlabDesc()), b.Constant(0.5));
				const NodeId coat = b.Weight(b.Slab(coatDesc), b.Constant(0.5));
				b.SetRoot(b.Weight(b.Layer(coat, base, b.Constant(1.0e-4)), b.Constant(0.9)));
				return b.Build();
			};
			const SlabGraph onBase = build(true, false, false);
			const std::vector<Diagnostic> baseDiagnostics = Validate(onBase);
			Require(!HasErrors(baseDiagnostics), "a registered kind on the base validates:\n" + FormatDiagnostics(onBase, baseDiagnostics));
			Require(HasCode(Validate(build(false, true, false)), DiagnosticCode::UnsupportedTopology), "a registered kind on a Layer's top is reported");
			Require(HasCode(Validate(build(true, false, true)), DiagnosticCode::UnsupportedTopology), "a registered kind under a Mix is reported");
		}

		{
			SlabGraph g = good;
			g.root = 99;
			Require(HasCode(Validate(g), DiagnosticCode::InvalidRoot), "bad root reported");
		}
		{
			SlabGraph g = good;
			g.nodes.push_back({ NodeKind::Weight, kInvalidId, 7, kInvalidId, g.slabs[0].roughness, kInvalidId, "forward" });
			Require(HasCode(Validate(g), DiagnosticCode::InvalidNodeReference), "forward child reported");
		}
		{
			SlabGraphBuilder b;
			SlabDesc desc = b.DefaultSlabDesc();
			desc.f0 = b.Constant(1.5, 0.04, 0.04);
			b.SetRoot(b.Slab(desc));
			const SlabGraph g = b.Build();
			Require(HasCode(Validate(g), DiagnosticCode::ConstantOutOfRange), "F0 > 1 reported");
		}
		{
			SlabGraphBuilder b;
			SlabDesc desc = b.DefaultSlabDesc();
			desc.roughness = b.Constant(0.5, 0.5, 0.5);
			b.SetRoot(b.Slab(desc));
			const SlabGraph g = b.Build();
			Require(HasCode(Validate(g), DiagnosticCode::ComponentMismatch), "color roughness reported");
		}
		{
			SlabGraph g = good;
			g.values.back().texture = 42;
			Require(HasCode(Validate(g), DiagnosticCode::InvalidTextureReference), "bad texture reported");
		}
		{
			SlabGraphBuilder b;
			const NodeId used = b.Slab(b.DefaultSlabDesc());
			b.Slab(b.DefaultSlabDesc());
			b.SetRoot(used);
			const std::vector<Diagnostic> d = Validate(b.Build());
			Require(!HasErrors(d) && HasCode(d, DiagnosticCode::UnreachableNode), "unreachable node is a warning");
		}
		{
			SlabGraphBuilder b;
			const uint32_t tex = b.AddTexture({ "n", 0, ColorSpace::Linear, TextureUsage::Color });
			SlabDesc desc = b.DefaultSlabDesc();
			desc.normal.texture = tex;
			b.SetRoot(b.Slab(desc));
			const std::vector<Diagnostic> d = Validate(b.Build());
			Require(!HasErrors(d) && HasCode(d, DiagnosticCode::TextureUsageMismatch), "normal map with color usage is a warning");
		}
	}

	void TestProgramIdentity() {
		SlabGraph opaque = MakeTexturedGraph(0.5, false);
		SlabGraph masked = MakeTexturedGraph(0.5, true);
		const ProgramInfo opaqueInfo = AnalyzeProgram(opaque);
		const ProgramInfo maskedInfo = AnalyzeProgram(masked);
		Require(opaqueInfo.programTemplate == ProgramTemplate::Single, "opaque slab is the single template");
		Require(maskedInfo.programTemplate == ProgramTemplate::SingleCoverage, "weighted slab is the coverage template");
		Require(opaqueInfo.topologyHash != maskedInfo.topologyHash, "coverage changes the program");
		Require(maskedInfo.textureSampleCount == 1, "albedo and alpha share one texture sample");
		Require(maskedInfo.uvSetMask == 1u, "uv set 0 only");

		// Instance edits: a new tint (including the foldable identity 1.0) keeps the program and changes the instance.
		const SlabGraph original = opaque;
		const ValueId tintId = opaque.values[opaque.slabs[0].diffuseAlbedo].args[0];
		Require(SetConstant(opaque, tintId, { 1.0, 1.0, 1.0, 0.0 }), "tint is a constant");
		Require(TopologyHash(opaque) == TopologyHash(original), "tint edit keeps the program");
		Require(InstanceHash(opaque) != InstanceHash(original), "tint edit changes the instance");

		// A different texture identity is instance data; a different channel is program data.
		SlabGraph retextured = original;
		retextured.textures[0].sourcePath = "other.dds";
		Require(TopologyHash(retextured) == TopologyHash(original), "texture identity is instance data");
		SlabGraph rechanneled = masked;
		rechanneled.values.back().channels[0] = 0;
		Require(TopologyHash(rechanneled) != TopologyHash(masked), "channel selection is program data");

		// A coat over a mix of two layers has no template (SlabProgram.h); the compiler's tiers reduce it (SlabCompilerTests).
		SlabGraphBuilder b;
		const NodeId base = b.Slab(b.DefaultSlabDesc());
		const NodeId coat = b.Slab(b.DefaultSlabDesc());
		const NodeId inner = b.Layer(coat, base, b.Constant(1.0e-4));
		b.SetRoot(b.Layer(coat, b.Mix(inner, base, b.Constant(0.5)), b.Constant(1.0e-4)));
		const SlabGraph layered = b.Build();
		std::vector<Diagnostic> diagnostics;
		Require(AnalyzeProgram(layered, &diagnostics).programTemplate == ProgramTemplate::Unsupported, "Layer(S, Mix(Layer, S)) has no template");
		Require(HasCode(diagnostics, DiagnosticCode::UnsupportedTopology), "unsupported topology reported");

		const std::string dump = DumpGraph(masked);
		Require(dump.find("node n1 = weight n0") != std::string::npos && dump.find("t0.a uv0") != std::string::npos, "dump shows the tree:\n" + dump);
	}

	void TestMicrofacetTerms() {
		// D integrates to 1 over projected microfacet area: integral of D(h) cos(theta_h) dw_h = 1.
		for (double alpha : { 0.05, 0.3, 1.0 }) {
			// Substitute c = cos(theta_h), dw = 2 pi dc, then c = 1 - s^4 so samples crowd at the peak near c = 1.
			const uint32_t n = 1u << 16;
			double sum = 0.0;
			for (uint32_t i = 0; i < n; ++i) {
				const double s = (double(i) + 0.5) / double(n);
				const double c = 1.0 - s * s * s * s;
				const double dc = 4.0 * s * s * s / double(n);
				sum += GgxD(alpha, c) * c * 2.0 * kPi * dc;
			}
			Require(std::abs(sum - 1.0) < 2e-3, Fmt("GGX D normalizes (alpha %.2f: %.5f)", alpha, sum));
		}
		Require(std::abs(SmithG1(0.5, 1.0) - 1.0) < 1e-12, "G1 is 1 at normal incidence");
		const Vec3 f = SchlickFresnel(Splat(0.04), Splat(1.0), 0.0);
		Require(std::abs(f.x - 1.0) < 1e-12, "Schlick reaches F90 at grazing");
	}

	void TestAlbedoTables() {
		// Interpolation error: the table against the same quadrature (grid 128) at off-node mu. Quadrature error: grid
		// 128 against grid 512.
		double worstTable = 0.0;
		double worstQuadrature = 0.0;
		for (double alpha : { 0.0036, 0.09, 0.36, 1.0 }) {
			for (double mu : { 0.013, 0.2, 0.57, 0.93 }) {
				const GgxAlbedoTerms direct = GgxDirectionalAlbedoTermsDirect(alpha, mu, 128);
				const GgxAlbedoTerms fine = GgxDirectionalAlbedoTermsDirect(alpha, mu, 512);
				const GgxAlbedoTerms table = GgxDirectionalAlbedoTerms(alpha, mu);
				worstTable = (std::max)(worstTable, std::abs(direct.Ess() - table.Ess()));
				worstQuadrature = (std::max)(worstQuadrature, std::abs(direct.Ess() - fine.Ess()));
				Require(fine.Ess() <= 1.0 + 1e-6 && fine.Ess() > 0.0, Fmt("Ess in (0, 1] (alpha %.4f mu %.3f: %.6f)", alpha, mu, fine.Ess()));
			}
		}
		std::printf("  albedo quadrature error (128 vs 512) %.2e\n", worstQuadrature);
		Require(worstTable < 1e-4, Fmt("albedo table interpolation error %.2e", worstTable));
		Require(worstQuadrature < 1e-3, Fmt("albedo quadrature error %.2e", worstQuadrature));
		Require(GgxDirectionalAlbedoTerms(0.0036, 0.8).Ess() > 0.999, "a near-mirror loses almost no energy");
		Require(GgxDirectionalAlbedoTerms(1.0, 0.5).Ess() < GgxDirectionalAlbedoTerms(0.36, 0.5).Ess(), "rougher lobes lose more energy");
		std::printf("  albedo table max interpolation error %.2e\n", worstTable);
	}

	void TestFujiiOrenNayar() {
		double worstApprox = 0.0;
		for (double sigma : { 0.25, 0.5, 1.0 }) {
			// Hemispherical average of the quadrature E_FON against the closed form.
			const uint32_t steps = 512;
			double sum = 0.0;
			for (uint32_t i = 0; i < steps; ++i) {
				const double mu = (double(i) + 0.5) / double(steps);
				sum += FonDirectionalAlbedo(sigma, mu) * mu;
			}
			const double average = 2.0 * sum / double(steps);
			Require(std::abs(average - FonAverageAlbedo(sigma)) < 2e-3,
				Fmt("E_FON average matches closed form (sigma %.2f: %.5f vs %.5f)", sigma, average, FonAverageAlbedo(sigma)));
			for (double mu : { 0.05, 0.3, 0.7, 1.0 }) {
				worstApprox = (std::max)(worstApprox, std::abs(FonDirectionalAlbedoApprox(sigma, mu) - FonDirectionalAlbedoDirect(sigma, mu, 160)));
			}
		}
		std::printf("  BR's E_FON polynomial: max error %.2e\n", worstApprox);
		Require(worstApprox < 1e-2, Fmt("BR's E_FON fit is within 1e-2 of quadrature (%.2e)", worstApprox));
	}

	void TestSpecularAlbedoConsistency() {
		double worst = 0.0;
		for (double roughness : { 0.06, 0.3, 0.6, 1.0 }) {
			SlabParameters p;
			p.diffuseAlbedo = Splat(0.0);
			p.f0 = { 0.9, 0.6, 0.2 };
			p.roughness = roughness;
			const SlabReferenceModel model(p);
			for (double mu : { 0.1, 0.5, 1.0 }) {
				const Vec3 generic = model.DirectionalAlbedo(DirectionFromCosine(mu));
				const Vec3 closed = model.SpecularDirectionalAlbedo(mu);
				const double error = MaxComponent({ std::abs(generic.x - closed.x), std::abs(generic.y - closed.y), std::abs(generic.z - closed.z) });
				worst = (std::max)(worst, error);
			}
		}
		std::printf("  specular albedo, generic vs closed form: max error %.2e\n", worst);
		Require(worst < 3e-3, Fmt("specular albedo agrees (%.2e)", worst));
	}

	void TestWhiteFurnace() {
		// rho = 1, sigma = 0: Lambert under the albedo-scaled specular conserves exactly, for any F0 <= 1 and F90 = 1.
		double worst = 0.0;
		for (Vec3 f0 : { Splat(0.04), Splat(0.5), Vec3{ 0.9, 0.6, 0.2 } }) {
			for (double roughness : { 0.06, 0.3, 0.6, 1.0 }) {
				SlabParameters p;
				p.diffuseAlbedo = Splat(1.0);
				p.f0 = f0;
				p.roughness = roughness;
				const SlabReferenceModel model(p);
				for (double mu : { 0.1, 0.5, 1.0 }) {
					const Vec3 albedo = model.DirectionalAlbedo(DirectionFromCosine(mu));
					worst = (std::max)(worst, MaxComponent({ std::abs(albedo.x - 1.0), std::abs(albedo.y - 1.0), std::abs(albedo.z - 1.0) }));
				}
			}
		}
		std::printf("  white furnace (rho 1, sigma 0): max |albedo - 1| %.2e\n", worst);
		Require(worst < 5e-3, Fmt("white furnace is 1 (%.2e)", worst));

		// EON alone (no specular) conserves for rho = 1 at any sigma.
		double worstEon = 0.0;
		for (double sigma : { 0.5, 1.0 }) {
			SlabParameters p;
			p.diffuseAlbedo = Splat(1.0);
			p.diffuseRoughness = sigma;
			p.f0 = Splat(0.0);
			p.f90 = Splat(0.0);
			const SlabReferenceModel model(p);
			for (double mu : { 0.1, 0.5, 1.0 }) {
				worstEon = (std::max)(worstEon, std::abs(model.DirectionalAlbedo(DirectionFromCosine(mu)).x - 1.0));
			}
		}
		std::printf("  EON furnace (rho 1): max |albedo - 1| %.2e\n", worstEon);
		Require(worstEon < 5e-3, Fmt("EON furnace is 1 (%.2e)", worstEon));

		// A passive coloured material never creates energy.
		SlabParameters p;
		p.diffuseAlbedo = { 0.8, 0.5, 0.2 };
		p.diffuseRoughness = 0.7;
		p.roughness = 0.4;
		const SlabReferenceModel model(p);
		for (double mu : { 0.05, 0.5, 1.0 }) {
			Require(MaxComponent(model.DirectionalAlbedo(DirectionFromCosine(mu))) < 1.0, "passive material albedo < 1");
		}
	}

	void TestReciprocity() {
		SlabParameters p;
		p.diffuseAlbedo = { 0.7, 0.4, 0.3 };
		p.diffuseRoughness = 0.6;
		p.f0 = { 0.3, 0.2, 0.1 };
		p.roughness = 0.5;
		const SlabReferenceModel model(p);
		const Vec3 a = DirectionFromAngles(0.4, 0.3);
		const Vec3 b = DirectionFromAngles(1.1, 2.0);
		const Vec3 ab = model.EvaluateDiffuse(a, b);
		const Vec3 ba = model.EvaluateDiffuse(b, a);
		Require(std::abs(ab.x - ba.x) < 1e-12 && std::abs(ab.z - ba.z) < 1e-12, "diffuse is reciprocal");
		Require(MaxComponent(model.Evaluate(Vec3{ 0, 0, -1 }, b)) == 0.0, "no response below the horizon");
	}

	// P3.5 storage: the header round-trips every field; closure 1's halves stay within the documented bounds (values in
	// [0, 1] within 2^-11 relative, the octahedral normal within 1e-3 rad); the half conversion matches IEEE round to
	// nearest even.
	void TestStorage() {
		for (uint32_t count = 1; count <= 4; ++count) {
			for (uint32_t tmpl = 0; tmpl < 6; ++tmpl) {
				SlabHeader h{ kSlabStorageLayoutVersion, count, tmpl, count / 2, (tmpl + count) % 8, (tmpl & 1) != 0, (count & 1) != 0, (tmpl & 2) != 0,
					(tmpl & 4) != 0, true, (count & 2) != 0, (tmpl & 1) != 0 ? 16u + (tmpl * 3u + count) % 16u : 0u };
				const SlabHeader d = DecodeSlabHeader(EncodeSlabHeader(h));
				Require(d.layoutVersion == h.layoutVersion && d.closureCount == h.closureCount && d.programTemplate == h.programTemplate
							&& d.tier == h.tier && d.basisCount == h.basisCount && d.multipleNormals == h.multipleNormals
							&& d.coloredTransmission == h.coloredTransmission && d.fuzz == h.fuzz && d.glint == h.glint && d.written == h.written
							&& d.domain == h.domain && d.extensionKind == h.extensionKind,
					"header round trip");
			}
		}
		Require(DecodeSlabHeader(0).layoutVersion == 0, "a cleared header has no layout");
		// Layout 5 (P5b.3): a domain pixel is its own; a slab pixel or a cleared header is not.
		SlabHeader domain{ kSlabStorageLayoutVersion };
		domain.domain = true;
		domain.written = true;
		Require(SlabHeaderIsDomain(DecodeSlabHeader(EncodeSlabHeader(domain))) && EncodeSlabHeader(domain) == (kSlabStorageLayoutVersion | 1u << 19 | 1u << 31),
			"a domain header sets bit 19");
		Require(!SlabHeaderIsDomain(DecodeSlabHeader(0)) && !SlabHeaderHasCoat(DecodeSlabHeader(EncodeSlabHeader(domain))), "domain is only bit 19");
		// Layout 6 (P5b.5): the extension kind is bits 20-24 and makes a one-closure pixel complex.
		SlabHeader extension{ kSlabStorageLayoutVersion, 1, 1, 0, 1 };
		extension.written = true;
		Require(!SlabHeaderIsComplex(extension), "one plain closure is simple");
		extension.extensionKind = 31;
		Require(EncodeSlabHeader(extension) == (kSlabStorageLayoutVersion | 1u << 4 | 1u << 7 | 1u << 12 | 31u << 20 | 1u << 31),
			"the extension kind is bits 20-24");
		Require(SlabHeaderIsComplex(DecodeSlabHeader(EncodeSlabHeader(extension))), "an extension kind makes the pixel complex");

		Require(FloatToHalf(1.0f) == 0x3c00 && FloatToHalf(0.5f) == 0x3800 && FloatToHalf(-2.0f) == 0xc000, "half of exact values");
		Require(FloatToHalf(1.0f + 1.0f / 2048.0f) == 0x3c00, "ties round to even (down)");
		Require(FloatToHalf(1.0f + 3.0f / 2048.0f) == 0x3c02, "ties round to even (up)");
		Require(FloatToHalf(65520.0f) == 0x7c00 && FloatToHalf(65519.0f) == 0x7bff, "overflow to infinity");
		Require(FloatToHalf(5.960464477539063e-8f) == 0x0001, "smallest subnormal");
		for (uint32_t h = 0; h < 0x7c00; ++h) {
			Require(FloatToHalf(HalfToFloat(static_cast<uint16_t>(h))) == h, "every finite half round-trips");
		}

		double worstValue = 0.0;
		double worstAngle = 0.0;
		uint32_t state = 12345u;
		auto next = [&]() {
			state = state * 1664525u + 1013904223u;
			return (state >> 8) / 16777216.0;
		};
		for (int i = 0; i < 20000; ++i) {
			StoredCover c;
			c.transmittance = { next(), next(), next() };
			c.coverage = next();
			c.f0 = next() * 0.2;
			c.baseRoughness = next();
			c.baseNormal = DirectionFromAngles(std::acos(2.0 * next() - 1.0), 2.0 * kPi * next());
			const StoredCover d = DecodeCover(EncodeCover(c));
			const double values[][2] = { { c.transmittance.x, d.transmittance.x }, { c.transmittance.y, d.transmittance.y },
				{ c.transmittance.z, d.transmittance.z }, { c.coverage, d.coverage }, { c.f0, d.f0 }, { c.baseRoughness, d.baseRoughness } };
			for (const auto& v : values) {
				worstValue = (std::max)(worstValue, std::abs(v[0] - v[1]) / (std::max)(v[0], 6.1e-5));
			}
			worstAngle = (std::max)(worstAngle, std::acos(std::clamp(Dot(c.baseNormal, d.baseNormal), -1.0, 1.0)));
		}
		std::printf("  storage: worst relative value error %.3g, worst normal error %.3g rad\n", worstValue, worstAngle);

		// The fuzz record (layout 3): weight and roughness within half a 10-bit step, colour within half a step in sqrt space.
		double worstFuzz = 0.0;
		for (int i = 0; i < 20000; ++i) {
			StoredFuzz z;
			z.color = { next(), next() * next(), next() };
			z.weight = next();
			z.roughness = next();
			const StoredFuzz d = DecodeFuzz(EncodeFuzz(z));
			const double errors[] = { std::abs(std::sqrt(z.color.x) - std::sqrt(d.color.x)), std::abs(std::sqrt(z.color.y) - std::sqrt(d.color.y)),
				std::abs(std::sqrt(z.color.z) - std::sqrt(d.color.z)), std::abs(z.weight - d.weight), std::abs(z.roughness - d.roughness) };
			for (double e : errors) worstFuzz = (std::max)(worstFuzz, e);
		}
		std::printf("  fuzz record: worst error %.3g (sqrt space for colour)\n", worstFuzz);
		Require(worstFuzz <= 0.5 / 1023.0 + 1e-9, Fmt("fuzz record within half a 10-bit step (%.3g)", worstFuzz));
		Require(worstValue <= 1.0 / 2048.0 + 1e-9, Fmt("closure values within 2^-11 relative (%.3g)", worstValue));
		Require(worstAngle <= 1e-3, Fmt("normal within 1e-3 rad (%.3g)", worstAngle));
	}

	struct TestCase {
		const char* name;
		void (*fn)();
	};

} // namespace

int main() {
	const TestCase tests[] = {
		{ "BuilderFolding", TestBuilderFolding },
		{ "Validation", TestValidation },
		{ "ProgramIdentity", TestProgramIdentity },
		{ "MicrofacetTerms", TestMicrofacetTerms },
		{ "AlbedoTables", TestAlbedoTables },
		{ "FujiiOrenNayar", TestFujiiOrenNayar },
		{ "SpecularAlbedoConsistency", TestSpecularAlbedoConsistency },
		{ "WhiteFurnace", TestWhiteFurnace },
		{ "Reciprocity", TestReciprocity },
		{ "Storage", TestStorage },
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
