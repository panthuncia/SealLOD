// Storage layout 11 (docs/material/Materials_Storage_Layout.md; Materials_Overhaul_Plan.md §16 items 7 and 17): the header,
// the guide targets, the record and the pool addressing, encoded and decoded on the CPU. Checks every precision bound the doc
// states, that a simple pixel's texels are today's, and that a decoded record lights within tolerance of the normal form it
// came from (NormalFormModel), with registered closure kinds of both record sizes and extensions of both sizes (test-only
// kinds registered here), with and without the extension table. Prints the bound table and the record sizes the doc quotes. CPU only, about a second.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabNormalForm.h"
#include "SlabCore/SlabRecord.h"
#include "SlabCore/SlabSubsurface.h"
#include "SlabCore/SlabStorage.h"
#include "SlabCore/SlabSurface.h"
#include "SlabCore/SlabTables.h"

using namespace slab;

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

	// Test-only registered kinds. The record only stores them, so each answers as the Slab kind does: closures of 16 and 32 B
	// records (ids 16, 17) and Distribution extensions of one and two units (ids 20, 21) whose modulation is 1.
	class TestRecordClosure final : public ClosureKindModel {
	public:
		TestRecordClosure(uint32_t id, uint32_t words) : id_(id), words_(words) {}
		ClosureKind Id() const override { return static_cast<ClosureKind>(id_); }
		std::string_view Name() const override { return words_ == 4 ? "TEST_RECORD_4" : "TEST_RECORD_8"; }
		std::string_view HlslType() const override { return "SlabClosureTestRecord"; }
		std::string_view HlslInclude() const override { return "TestKinds/testRecord.hlsli"; }
		static SurfaceClosure AsSlab(SurfaceClosure c) {
			c.kind = ClosureKind::Slab;
			return c;
		}
		const ClosureKindModel& Slab() const { return KindOf(ClosureKind::Slab); }
		SurfaceResponse EvaluateLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v) const override { return Slab().EvaluateLocal(t, AsSlab(c), l, v); }
		SurfaceResponse Albedo(const SlabTables& t, const SurfaceClosure& c, double muV) const override { return Slab().Albedo(t, AsSlab(c), muV); }
		SurfaceResponse AverageAlbedo(const SlabTables& t, const SurfaceClosure& c) const override { return Slab().AverageAlbedo(t, AsSlab(c)); }
		bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override { return Slab().LobeEligible(AsSlab(c), lobe); }
		Vec3 SampleLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 v, double u0, double u1, uint32_t lobe) const override {
			return Slab().SampleLocal(t, AsSlab(c), v, u0, u1, lobe);
		}
		double PdfLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v, uint32_t lobe) const override { return Slab().PdfLocal(t, AsSlab(c), l, v, lobe); }
		ClosureShape Shape(const SlabTables& t, const SurfaceClosure& c) const override { return Slab().Shape(t, AsSlab(c)); }
		double GuideInverseEss(const SlabTables& t, const SurfaceClosure& c, double muV) const override { return Slab().GuideInverseEss(t, AsSlab(c), muV); }
		uint32_t RecordWords() const override { return words_; }
		SurfaceClosure FromBase(const SurfaceClosure& base, const KindWords&) const override {
			SurfaceClosure c = base;
			c.kind = Id();
			return c;
		}
		std::vector<SurfaceClosure> ExampleClosures() const override { return {}; }

	private:
		uint32_t id_;
		uint32_t words_;
	};

	class TestRecordExtension final : public ExtensionKindModel {
	public:
		TestRecordExtension(uint32_t id, uint32_t units) : id_(id), units_(units) {}
		ExtensionKind Id() const override { return static_cast<ExtensionKind>(id_); }
		std::string_view Name() const override { return units_ == 1 ? "TEST_EXT_1" : "TEST_EXT_2"; }
		std::string_view HlslType() const override { return "SlabExtensionTestRecord"; }
		std::string_view HlslInclude() const override { return "TestKinds/testRecordExtension.hlsli"; }
		uint32_t Units() const override { return units_; }
		KindWords Encode(std::span<const double>) const override { return {}; }
		KindPayload PayloadOf(const KindWords&) const override { return {}; }
		std::vector<SurfaceExtension> ExampleExtensions() const override { return {}; }

	private:
		uint32_t id_;
		uint32_t units_;
	};

	const TestRecordClosure kRecord4(16, 4), kRecord8(17, 8);
	const TestRecordExtension kExtension1(20, 1), kExtension2(21, 2);

	void RegisterTestKinds() {
		RegisterClosureKind(kRecord4);
		RegisterClosureKind(kRecord8);
		RegisterExtensionKind(kExtension1);
		RegisterExtensionKind(kExtension2);
		// The materials module's Fresnel and Frame extensions (OP9.5b, SlabKinds.h).
		RegisterExtensionKind(ThinFilmExtension());
		RegisterExtensionKind(AnisotropyExtension());
		RegisterExtensionKind(F82Extension());
		RegisterExtensionKind(InteriorExtension());
		RegisterExtensionKind(DiffuseTransmissionExtension());
		RegisterExtensionKind(SubsurfaceExtension());
		RegisterExtensionKind(SpecularTransmissionExtension());
	}

	// The bounds the doc states (Materials_Storage_Layout.md §6). Each check records the worst value seen.
	struct Bound {
		double limit = 0.0;
		double worst = 0.0;
		std::string what;
	};
	std::map<std::string, Bound>& Bounds() {
		static std::map<std::string, Bound> bounds;
		return bounds;
	}
	void Within(const std::string& key, double error, double limit, const std::string& what) {
		Bound& b = Bounds()[key];
		b.limit = limit;
		b.what = what;
		b.worst = (std::max)(b.worst, error);
		Require(error <= limit, key + ": error " + Fmt("%.3g", error) + " past its bound " + Fmt("%.3g", limit) + " (" + what + ")");
	}

	constexpr double kLinear10 = 0.5 / 1023.0 + 1.0e-12;
	constexpr double kUnorm16 = 0.5 / 65535.0 + 1.0e-12;
	constexpr double kUnorm8 = 0.5 / 255.0 + 1.0e-12;
	// sqrt-space unorm: |dc| <= 2 sqrt(c) ds + ds^2, ds = 0.5 / (2^b - 1).
	double SqrtBound(double c, double steps) {
		const double ds = 0.5 / steps;
		return 2.0 * std::sqrt((std::max)(c, 0.0)) * ds + ds * ds + 1.0e-12;
	}
	double HalfBound(double v) { return std::abs(v) * std::ldexp(1.0, -11) + std::ldexp(1.0, -25); }
	double Angle(Vec3 a, Vec3 b) { return std::acos(std::clamp(Dot(Normalize(a), Normalize(b)), -1.0, 1.0)); }

	void WithinRgb(const std::string& key, Vec3 a, Vec3 b, double limitX, double limitY, double limitZ, const std::string& what) {
		Within(key, (std::max)({ std::abs(a.x - b.x) / limitX, std::abs(a.y - b.y) / limitY, std::abs(a.z - b.z) / limitZ }), 1.0, what);
	}
	void WithinSqrt10(const std::string& key, Vec3 decoded, Vec3 original) {
		WithinRgb(key, decoded, original, SqrtBound(original.x, 1023.0), SqrtBound(original.y, 1023.0), SqrtBound(original.z, 1023.0),
			"sqrt-space unorm10: 2 sqrt(c) / 2046 + 1 / 2046^2 (ratio to the bound)");
	}

	const TexelSampler kNoTextures = [](const SlabGraph&, const ValueNode&) { return std::array<double, 4>{}; };

	struct Builder {
		SlabGraphBuilder b;

		NodeId Dielectric(Vec3 albedo, double roughness, double diffuseRoughness = 0.0, Vec3 f90 = Splat(1.0)) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(albedo.x, albedo.y, albedo.z);
			d.roughness = b.Constant(roughness);
			d.diffuseRoughness = b.Constant(diffuseRoughness);
			d.f90 = b.Constant(f90.x, f90.y, f90.z);
			return b.Slab(d, "dielectric");
		}
		NodeId Metal(Vec3 f0, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0.x, f0.y, f0.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "metal");
		}
		NodeId Coat(double f0, double roughness, Vec3 tint, double distance) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0, f0, f0);
			d.roughness = b.Constant(roughness);
			d.mediumTransmittance = b.Constant(tint.x, tint.y, tint.z);
			d.mediumDistance = b.Constant(distance);
			return b.Slab(d, "coat");
		}
		NodeId Fuzz(Vec3 color, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.kind = ClosureKind::Fuzz;
			d.diffuseAlbedo = b.Constant(color.x, color.y, color.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "fuzz");
		}
		ValueId C(double v) { return b.Constant(v); }
		NormalForm Flatten(NodeId root) {
			b.SetRoot(root);
			return FlattenSurface(b.Build(), kNoTextures);
		}
	};

	std::vector<std::pair<Vec3, Vec3>> Pairs() {
		std::vector<std::pair<Vec3, Vec3>> out;
		for (double tv : { 0.05, 0.45, 0.85, 1.2, 1.45 }) {
			for (double pv : { 0.0, 2.2 }) {
				const Vec3 v = DirectionFromAngles(tv, pv);
				for (double tl : { 0.05, 0.5, 0.95, 1.3, 1.5 }) {
					for (double pl : { 0.4, 1.9, 3.4, 4.9 }) {
						out.push_back({ DirectionFromAngles(tl, pl), v });
					}
				}
				out.push_back({ { -v.x, -v.y, v.z }, v });
			}
		}
		return out;
	}

	// --- Fixtures -----------------------------------------------------------------------------------------------------------

	struct Fixture {
		std::string name;
		NormalForm form;
	};

	std::vector<Fixture> Fixtures() {
		std::vector<Fixture> out;
		{
			Builder t;
			out.push_back({ "single slab (simple)", t.Flatten(t.Dielectric({ 0.7, 0.4, 0.2 }, 0.4, 0.3, Splat(1.0))) });
		}
		{
			Builder t;
			out.push_back({ "single slab, F90 0.6 (not simple)", t.Flatten(t.Dielectric({ 0.7, 0.4, 0.2 }, 0.4, 0.3, { 0.6, 0.5, 0.4 })) });
		}
		{
			Builder t;
			const NodeId coat = t.Coat(0.05, 0.1, { 0.8, 0.6, 0.4 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.7, 0.4, 0.2 }, 0.5, 0.5);
			out.push_back({ "coat over slab", t.Flatten(t.b.Layer(coat, base, t.C(1.0e-3))) });
		}
		{
			Builder t;
			out.push_back({ "Mix(dielectric, metal)", t.Flatten(t.b.Mix(t.Dielectric({ 0.7, 0.4, 0.2 }, 0.45), t.Metal({ 0.95, 0.64, 0.54 }, 0.2), t.C(0.3))) });
		}
		{
			Builder t;
			const NodeId fuzz = t.b.Weight(t.Fuzz({ 0.9, 0.3, 0.3 }, 0.6), t.C(0.6));
			const NodeId coat = t.Coat(0.04, 0.15, { 0.9, 0.9, 0.7 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.2, 0.5, 0.7 }, 0.6);
			out.push_back({ "Layer(Mix(W(fuzz), coat), slab)", t.Flatten(t.b.Layer(t.b.Mix(fuzz, coat, t.C(0.4)), base, t.C(1.0e-3))) });
		}
		{
			Builder t;
			const NodeId a = t.Dielectric({ 0.8, 0.8, 0.8 }, 0.3);
			const NodeId b = t.Metal({ 0.95, 0.64, 0.54 }, 0.15);
			const NodeId c = t.Dielectric({ 0.1, 0.4, 0.1 }, 0.8, 0.9);
			out.push_back({ "three-way Mix", t.Flatten(t.b.Mix(t.b.Mix(a, b, t.C(0.4)), c, t.C(0.3))) });
		}
		{
			Builder t;
			const NodeId coat = t.Coat(0.05, 0.08, { 1.0, 1.0, 1.0 }, 1.0e-3);
			const NodeId white = t.Dielectric({ 0.95, 0.95, 0.95 }, 0.5);
			const NodeId dark = t.Metal({ 0.05, 0.05, 0.05 }, 0.3);
			out.push_back({ "Layer(coat, Mix(white, dark metal))", t.Flatten(t.b.Layer(coat, t.b.Mix(white, dark, t.C(0.5)), t.C(1.0e-3))) });
		}
		{
			Builder t;
			const NodeId c1 = t.Coat(0.04, 0.05, { 0.9, 0.9, 0.9 }, 1.0e-3);
			const NodeId c2 = t.Coat(0.08, 0.3, { 0.6, 0.8, 0.9 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.8, 0.5, 0.3 }, 0.5);
			out.push_back({ "Layer(Layer(c1, c2), slab)", t.Flatten(t.b.Layer(t.b.Layer(c1, c2, t.C(5.0e-4)), base, t.C(2.0e-3))) });
		}
		{
			Builder t;
			const NodeId c1 = t.Coat(0.04, 0.05, { 0.9, 0.9, 0.9 }, 1.0e-3);
			const NodeId c2 = t.Coat(0.08, 0.3, { 0.6, 0.8, 0.9 }, 1.0e-3);
			const NodeId c3 = t.Coat(0.05, 0.6, { 0.9, 0.6, 0.6 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.8, 0.5, 0.3 }, 0.5);
			const NodeId top = t.b.Mix(t.b.Layer(c1, c2, t.C(5.0e-4)), c3, t.C(0.35));
			out.push_back({ "Layer(Mix(Layer(c1, c2), c3), slab)", t.Flatten(t.b.Layer(top, base, t.C(2.0e-3))) });
		}
		{
			Builder t;
			const NodeId coat = t.Coat(0.05, 0.1, { 0.7, 0.8, 1.0 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.9, 0.9, 0.9 }, 0.5);
			out.push_back({ "Layer(Weight(coat, 0.35), slab)", t.Flatten(t.b.Layer(t.b.Weight(coat, t.C(0.35)), base, t.C(1.0e-3))) });
		}
		{
			Builder t;
			const NodeId varnish = t.Coat(0.05, 0.08, { 1.0, 1.0, 1.0 }, 1.0e-3);
			const NodeId decal = t.Dielectric({ 0.05, 0.05, 0.05 }, 0.4);
			const NodeId wood = t.Dielectric({ 0.9, 0.8, 0.7 }, 0.6);
			const NodeId inner = t.b.Layer(t.b.Weight(decal, t.C(0.5)), wood, t.C(1.0e-4));
			out.push_back({ "Layer(varnish, Layer(W(decal, 0.5), wood))", t.Flatten(t.b.Layer(varnish, inner, t.C(1.0e-3))) });
		}
		{
			Builder t;
			const NodeId fuzz = t.b.Weight(t.Fuzz({ 0.5, 0.6, 0.9 }, 0.4), t.C(0.8));
			const NodeId coat = t.Coat(0.04, 0.12, { 0.95, 0.9, 0.8 }, 1.0e-3);
			const NodeId a = t.Dielectric({ 0.6, 0.3, 0.2 }, 0.55, 0.4);
			const NodeId b = t.Metal({ 0.9, 0.85, 0.6 }, 0.25);
			const NodeId body = t.b.Layer(coat, t.b.Mix(a, b, t.C(0.3)), t.C(1.0e-3));
			out.push_back({ "Layer(W(fuzz), Layer(coat, Mix(a, b))): 4 closures, 2 covers", t.Flatten(t.b.Layer(fuzz, body, t.C(1.0e-3))) });
		}
		{
			// Weight at the root: storage normalizes it away (the coverage output decided the pixel).
			Builder t;
			const NodeId coat = t.Coat(0.05, 0.2, { 0.9, 0.9, 0.9 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.3, 0.6, 0.3 }, 0.7);
			out.push_back({ "Weight(Layer(coat, slab), 0.4) at the root", t.Flatten(t.b.Weight(t.b.Layer(coat, base, t.C(1.0e-3)), t.C(0.4))) });
		}
		return out;
	}

	double RootWeight(const NormalForm& form) {
		const RecordSurface canonical = CanonicalSurface(RecordSurface{ form });
		return form.closures.empty() ? 0.0 : form.closures[0].weight / (std::max)(canonical.form.closures[0].weight, 1.0e-300);
	}

	// --- Tests ----------------------------------------------------------------------------------------------------------------

	void TestHeader() {
		std::mt19937 rng(7);
		for (int k = 0; k < 2000; ++k) {
			RecordHeader h;
			h.closureCount = rng() % 5;
			h.coverCount = rng() % 4;
			h.extraBases = rng() % 4;
			const auto b = [&]() { return (rng() & 1u) != 0; };
			h.simple = b();
			h.domain = b();
			h.overlay = b();
			h.stateSum = b();
			h.slabClosure = b();
			h.fuzzClosure = b();
			h.registeredClosure = b();
			h.extensions = b();
			h.extensionTable = b();
			h.dielectricCover = b();
			h.fuzzCover = b();
			h.opaqueCover = b();
			h.written = b();
			h.interior = b();
			h.subsurface = b();
			const RecordHeader d = DecodeRecordHeader(EncodeRecordHeader(h));
			Require(EncodeRecordHeader(d) == EncodeRecordHeader(h) && d.closureCount == h.closureCount && d.coverCount == h.coverCount
					&& d.extraBases == h.extraBases && d.simple == h.simple && d.domain == h.domain && d.overlay == h.overlay && d.stateSum == h.stateSum
					&& d.extensions == h.extensions && d.extensionTable == h.extensionTable && d.registeredClosure == h.registeredClosure && d.written == h.written
					&& d.interior == h.interior && d.subsurface == h.subsurface,
				"header round trip");
			Require((EncodeRecordHeader(h) & 0x7c000000u) == 0u, "reserved header bits 26-30 must be 0");
			Require(((EncodeRecordHeader(h) >> 24) & 1u) == (h.interior ? 1u : 0u), "the interior bit is bit 24 (layout 9)");
			Require(((EncodeRecordHeader(h) >> 25) & 1u) == (h.subsurface ? 1u : 0u), "the subsurface bit is bit 25 (layout 10)");
		}
		// Bit positions, as the doc's table states them.
		RecordHeader simple;
		simple.closureCount = 1;
		simple.simple = true;
		simple.slabClosure = true;
		Require(EncodeRecordHeader(simple) == 0x8001101Bu, Fmt("simple header %.0f", static_cast<double>(EncodeRecordHeader(simple))));
		Require(ClassifyHeader(0u) == LightingClass::Background, "0 is background");
		Require(ClassifyHeader(EncodeRecordHeader(simple)) == LightingClass::Simple, "simple class");
		RecordHeader domain;
		domain.domain = true;
		Require(ClassifyHeader(EncodeRecordHeader(domain)) == LightingClass::Domain, "domain class");
		RecordHeader small;
		small.closureCount = 2;
		small.coverCount = 1;
		small.extraBases = 1;
		small.slabClosure = true;
		small.extensions = true;
		Require(ClassifyHeader(EncodeRecordHeader(small)) == LightingClass::Small, "small class");
		small.extensionTable = true;
		Require(ClassifyHeader(EncodeRecordHeader(small)) == LightingClass::General, "an extension table is general");
		small.extensionTable = false;
		small.registeredClosure = true;
		Require(ClassifyHeader(EncodeRecordHeader(small)) == LightingClass::General, "a registered kind is general");
		small.registeredClosure = false;
		small.closureCount = 3;
		Require(ClassifyHeader(EncodeRecordHeader(small)) == LightingClass::General, "three closures are general");
		// Layout 6 headers carry version 6: a layout 9 reader rejects them.
		Require(DecodeRecordHeader(EncodeSlabHeader(SlabHeader{ 6, 1 })).layoutVersion == 6u, "layout 6 header version");
	}

	// A simple pixel's texels (as the fixed writer stored them until stage 14d, and terrain's until OP7.2), with layout 7's Emissive.a.
	GuideTexels TodaysTexels(const SlabParameters& p, Vec3 normal, double opacity, double occlusion, Vec3 emission, double diffuseRoughness) {
		const auto u8 = [](double v) { return uint8_t(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); };
		const auto h = [](double v) { return FloatToHalf(float(v)); };
		GuideTexels g;
		g.baseColorOpacity = { u8(p.diffuseAlbedo.x), u8(p.diffuseAlbedo.y), u8(p.diffuseAlbedo.z), u8(opacity) };
		g.normalRoughness = { h(normal.x), h(normal.y), h(normal.z), h(std::clamp(p.roughness, 0.0, 1.0)) };
		g.specularAo = { u8(std::sqrt(p.f0.x)), u8(std::sqrt(p.f0.y)), u8(std::sqrt(p.f0.z)), u8(occlusion) };
		g.emissive = { h(emission.x), h(emission.y), h(emission.z), h(diffuseRoughness) };
		return g;
	}

	void TestSimplePixel() {
		std::mt19937 rng(11);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		for (int k = 0; k < 2000; ++k) {
			RecordSurface s;
			NormalFormClosure c;
			c.weight = 1.0;
			c.parameters.diffuseAlbedo = { u(rng), u(rng), u(rng) };
			c.parameters.f0 = { u(rng), u(rng), u(rng) };
			if (k % 3 == 0) {
				c.parameters.f0 = Splat(0.04);
			}
			c.parameters.f90 = F90FromF0(c.parameters.f0);
			c.parameters.roughness = u(rng);
			c.parameters.diffuseRoughness = k % 2 == 0 ? 0.0 : u(rng);
			s.form.closures.push_back(c);
			s.form.occlusion = u(rng);
			s.emission = { 4.0 * u(rng), u(rng), 100.0 * u(rng) };
			s.coverage = u(rng);
			const Vec3 normal = Normalize({ 2.0 * u(rng) - 1.0, 2.0 * u(rng) - 1.0, 2.0 * u(rng) - 1.0 });
			s.extras.push_back({ normal });
			Require(IsSimpleSurface(s), "a derived-F90 slab is simple");
			const EncodedSurface e = EncodeSurface(s);
			Require(e.record.empty() && DecodeRecordHeader(e.header).simple, "a simple pixel has no record");
			const GuideTexels today = TodaysTexels(c.parameters, normal, s.coverage, s.form.occlusion, s.emission, c.parameters.diffuseRoughness);
			Require(e.guide.baseColorOpacity == today.baseColorOpacity && e.guide.normalRoughness == today.normalRoughness
					&& e.guide.specularAo == today.specularAo && e.guide.emissive == today.emissive,
				"a simple pixel's texels are today's (Emissive.a aside)");

			const RecordSurface d = DecodeSurface(e.header, e.guide, e.record);
			const SlabParameters& q = d.form.closures[0].parameters;
			const SlabParameters& p = c.parameters;
			WithinRgb("simple: diffuse albedo", q.diffuseAlbedo, p.diffuseAlbedo, kUnorm8, kUnorm8, kUnorm8, "unorm8: 1/510 (ratio)");
			WithinRgb("simple: F0", q.f0, p.f0, SqrtBound(p.f0.x, 255.0), SqrtBound(p.f0.y, 255.0), SqrtBound(p.f0.z, 255.0),
				"sqrt unorm8: 2 sqrt(F0) / 510 + 1 / 510^2 (ratio)");
			Within("simple: roughness", std::abs(q.roughness - p.roughness) / HalfBound(p.roughness), 1.0, "half: 2^-11 relative (ratio)");
			Within("simple: diffuse roughness", std::abs(q.diffuseRoughness - p.diffuseRoughness) / HalfBound(p.diffuseRoughness), 1.0, "half: 2^-11 relative (ratio)");
			Within("simple: normal (rad)", Angle(d.extras[0].normal, normal), 1.0e-3, "half xyz, renormalized");
			Require(q.f90.x == F90FromF0(q.f0).x && q.f90.y == F90FromF0(q.f0).y && q.f90.z == F90FromF0(q.f0).z, "a simple pixel's F90 is derived");
			Within("emission (half)", std::abs(d.emission.z - s.emission.z) / HalfBound(s.emission.z), 1.0, "half: 2^-11 relative (ratio)");
		}
	}

	// A random slab closure, a fuzz, or a registered kind.
	void TestRecordFields() {
		std::mt19937 rng(23);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		for (int k = 0; k < 3000; ++k) {
			// Mix(a, Layer(coat or fuzz, b)): three closures, every field random.
			const auto slab = [&](bool medium) {
				NormalFormClosure c;
				SlabParameters& p = c.parameters;
				p.diffuseAlbedo = medium ? Splat(0.0) : Vec3{ u(rng), u(rng), u(rng) };
				p.f0 = { u(rng), u(rng), u(rng) };
				p.f90 = { u(rng), u(rng), u(rng) };
				p.roughness = std::pow(u(rng), 2.0);
				p.diffuseRoughness = u(rng);
				p.hasMedium = medium;
				p.mediumTransmittance = { u(rng), u(rng), u(rng) };
				p.mediumDistance = 1.0e-3;
				return c;
			};
			RecordSurface s;
			const double m = u(rng);
			const double topF = k % 4 == 0 ? 1.0 : u(rng);
			s.form.splits = { { SplitKind::Mix, 1.0 }, { SplitKind::Layer, m } };
			NormalFormClosure a = slab(false);
			a.weight = 1.0 - m;
			a.path = { { 0, 0 } };
			NormalFormClosure top = slab(true);
			if (k % 3 == 1) {
				top = NormalFormClosure{};
				top.parameters.kind = ClosureKind::Fuzz;
				top.parameters.diffuseAlbedo = { u(rng), u(rng), u(rng) };
				top.parameters.roughness = u(rng);
			}
			top.weight = m * topF;
			top.crossing = 2.0e-3;
			top.path = { { 0, 1 }, { 1, 0 } };
			NormalFormClosure b = slab(false);
			// Registered kinds of both record sizes, in the base and (with a medium) in the top.
			const auto registered = [&](NormalFormClosure& c, bool eight) {
				c.parameters.kind = eight ? kRecord8.Id() : kRecord4.Id();
				c.parameters.kindRecord = {};
				for (uint32_t w = 0; w < (eight ? 8u : 4u); ++w) {
					c.parameters.kindRecord[w] = uint32_t(rng());
				}
			};
			if (k % 5 == 2) {
				registered(b, k % 10 == 7);
			}
			if (k % 3 != 1 && k % 7 == 3) {
				registered(top, k % 2 == 0);
			}
			b.weight = m;
			b.path = { { 0, 1 }, { 1, 1 } };
			s.form.closures = { a, top, b };
			const auto randomNormal = [&]() { return Normalize({ 2.0 * u(rng) - 1.0, 2.0 * u(rng) - 1.0, 2.0 * u(rng) - 1.0 }); };
			s.extras.resize(3);
			s.extras[0].normal = randomNormal();
			s.extras[1].normal = randomNormal();
			s.extras[2].normal = k % 2 == 0 ? s.extras[0].normal : randomNormal();
			const auto registeredExtension = [&](const TestRecordExtension& kind) {
				RecordExtension e;
				e.kind = kind.Id();
				for (uint32_t w = 0; w < 4 * kind.Units(); ++w) {
					e.words[w] = uint32_t(rng());
				}
				e.strength = u(rng);
				return e;
			};
			if (top.parameters.kind != ClosureKind::Fuzz && k % 2 == 1) {
				// Glint on the coat: random context, strength.
				GlintContext g;
				g.cell = { uint32_t(rng() % kGlintPeriodCells), uint32_t(rng() % kGlintPeriodCells) };
				g.fraction = { u(rng) * 0.999, u(rng) * 0.999 };
				g.level = rng() % 17;
				g.blend = u(rng);
				g.sigma = { 0.5 + u(rng), 0.2 * u(rng), 0.5 + u(rng) };
				g.microRoughness = 0.01 + 0.2 * u(rng);
				s.extras[1].extensions.push_back(MakeGlintRecordExtension(g, u(rng)));
				// A second extension on the coat (k % 8 == 7: the table, two on one closure).
				if (k % 8 == 7) {
					s.extras[1].extensions.push_back(registeredExtension(kExtension2));
				}
			}
			// Registered extensions on the first base: one or two units (the table), or both kinds (two on one closure).
			if (k % 6 == 4) {
				s.extras[0].extensions.push_back(registeredExtension(k % 12 == 4 ? kExtension1 : kExtension2));
				if (k % 18 == 4) {
					s.extras[0].extensions.push_back(registeredExtension(k % 12 == 4 ? kExtension2 : kExtension1));
				}
			}
			// Glint on the second base alone (no table unless another extension needs one).
			if (k % 4 == 2 && b.parameters.kind == ClosureKind::Slab) {
				GlintContext g;
				g.cell = { uint32_t(rng() % kGlintPeriodCells), uint32_t(rng() % kGlintPeriodCells) };
				g.level = rng() % 17;
				g.blend = u(rng);
				g.sigma = { 0.5 + u(rng), 0.2 * u(rng), 0.5 + u(rng) };
				g.microRoughness = 0.05;
				s.extras[2].extensions.push_back(MakeGlintRecordExtension(g, u(rng)));
			}
			bool anyRegisteredExtension = false;
			for (const RecordClosureExtras& x : s.extras) {
				for (const RecordExtension& e : x.extensions) {
					anyRegisteredExtension = anyRegisteredExtension || e.kind != ExtensionKind::Glint;
				}
				anyRegisteredExtension = anyRegisteredExtension || x.extensions.size() > 1;
			}
			const EncodedSurface e = EncodeSurface(s);
			Require(RecordWordCount(e.header, e.record) == e.record.size(), "RecordWordCount reads the whole record");
			Require(DecodeRecordHeader(e.header).extensionTable == anyRegisteredExtension, "the table exactly when an extension is not a glint or a closure has two");
			const RecordSurface o = CanonicalSurface(s);
			const RecordSurface d = DecodeSurface(e.header, e.guide, e.record);
			Require(d.form.closures.size() == 3 && d.form.splits.size() == 2, "shape round trip");
			for (size_t i = 0; i < 3; ++i) {
				const NormalFormClosure& oc = o.form.closures[i];
				const NormalFormClosure& dc = d.form.closures[i];
				Require(oc.parameters.kind == dc.parameters.kind, "kind round trip");
				Require(oc.path.size() == dc.path.size(), "path round trip");
				for (size_t st = 0; st < oc.path.size(); ++st) {
					Require(oc.path[st].split == dc.path[st].split && oc.path[st].side == dc.path[st].side, "path step round trip");
				}
				Within("record: weight", std::abs(oc.weight - dc.weight) / (kUnorm16 * double(oc.path.size()) + 1.6e-5), 1.0,
					"product of unorm16 fractions: depth / 131070, +1 ulp at a Mix (ratio)");
				const Vec3 guideNormal = Normalize({ HalfToFloat(e.guide.normalRoughness[0]), HalfToFloat(e.guide.normalRoughness[1]),
					HalfToFloat(e.guide.normalRoughness[2]) });
				if (Dot(d.extras[i].normal, guideNormal) > 1.0 - 1.0e-12) {
					Within("record: basis 0 normal (rad)", Angle(o.extras[i].normal, d.extras[i].normal), 1.0e-3, "half xyz, renormalized");
				} else {
					Within("record: extra basis normal (rad)", Angle(o.extras[i].normal, d.extras[i].normal), 1.0e-4, "octahedral snorm16");
				}
				const SlabParameters& op = oc.parameters;
				const SlabParameters& dp = dc.parameters;
				if (op.kind == ClosureKind::Fuzz) {
					WithinSqrt10("record: fuzz colour", dp.diffuseAlbedo, op.diffuseAlbedo);
					Within("record: fuzz roughness", std::abs(dp.roughness - op.roughness), kUnorm16, "unorm16: 1/131070");
					continue;
				}
				if (op.hasMedium) {
					const Vec3 t = {
						std::pow(op.mediumTransmittance.x, oc.crossing / op.mediumDistance),
						std::pow(op.mediumTransmittance.y, oc.crossing / op.mediumDistance),
						std::pow(op.mediumTransmittance.z, oc.crossing / op.mediumDistance),
					};
					WithinRgb("record: cover T(1)", dp.mediumTransmittance, t, kLinear10, kLinear10, kLinear10, "linear unorm10: 1/2046 (ratio)");
				} else {
					WithinSqrt10("record: diffuse albedo", dp.diffuseAlbedo, op.diffuseAlbedo);
				}
				WithinSqrt10("record: F0", dp.f0, op.f0);
				WithinRgb("record: F90", dp.f90, op.f90, kLinear10, kLinear10, kLinear10, "linear unorm10: 1/2046 (ratio)");
				Within("record: roughness", std::abs(dp.roughness - op.roughness), kUnorm16, "unorm16: 1/131070");
				if (!op.hasMedium) {
					Within("record: diffuse roughness", std::abs(dp.diffuseRoughness - op.diffuseRoughness), kUnorm16, "unorm16: 1/131070");
				}
				Require(dp.kindRecord == op.kindRecord, "registered kind record round trip");
			}
			for (size_t i = 0; i < 3; ++i) {
				const std::vector<RecordExtension>& oe = o.extras[i].extensions;
				const std::vector<RecordExtension>& de = d.extras[i].extensions;
				Require(oe.size() == de.size(), "extension count round trip");
				for (size_t x = 0; x < oe.size(); ++x) {
					Require(oe[x].kind == de[x].kind, "extension kind round trip (in order)");
					Within("extension: strength", std::abs(oe[x].strength - de[x].strength), 0.5 / 63.0 + 1.0e-12, "unorm6: 1/126");
					if (oe[x].kind == ExtensionKind::Glint) {
						const GlintContext og = GlintContextOf(oe[x]);
						const GlintContext dg = GlintContextOf(de[x]);
						Require(og.level == dg.level, "glint level");
						Within("glint: fraction", (std::max)(std::abs(og.fraction[0] - dg.fraction[0]), std::abs(og.fraction[1] - dg.fraction[1])),
							0.5 / 2048.0 + 1.0e-12, "11 bits: 1/4096");
						Within("glint: blend", std::abs(og.blend - dg.blend), kUnorm8, "unorm8: 1/510");
						continue;
					}
					// A registered extension's words come back exactly, word 0's strength bits (26-31) aside.
					KindWords expected = oe[x].words;
					expected[0] &= 0x03ffffffu;
					Require(de[x].words == expected, "registered extension words round trip");
				}
			}
		}
	}

	struct LightRow {
		std::string name;
		uint32_t closures = 0;
		uint32_t covers = 0;
		uint32_t words = 0;
		bool simple = false;
		LightingClass cls = LightingClass::Simple;
		double error = 0.0;
	};

	// The decoded record against the form, both lit by NormalFormModel (N4, ChainStates), over 210 direction pairs.
	std::vector<LightRow> TestLighting() {
		std::vector<LightRow> rows;
		const auto pairs = Pairs();
		for (const Fixture& f : Fixtures()) {
			RecordSurface s{ f.form };
			const double root = RootWeight(f.form);
			const EncodedSurface e = EncodeSurface(s);
			const RecordSurface d = DecodeSurface(e.header, e.guide, e.record);
			const NormalFormModel original(f.form);
			const NormalFormModel decoded(d.form);
			double worst = 0.0;
			for (const auto& [l, v] : pairs) {
				const Vec3 a = decoded.Evaluate(l, v) * root;
				const Vec3 b = original.Evaluate(l, v);
				const auto rel = [](double x, double y) { return std::abs(x - y) / (std::max)(std::abs(y), 1.0e-3); };
				worst = (std::max)({ worst, rel(a.x, b.x), rel(a.y, b.y), rel(a.z, b.z) });
			}
			const RecordHeader h = DecodeRecordHeader(e.header);
			rows.push_back({ f.name, h.closureCount, h.coverCount, static_cast<uint32_t>(e.record.size()), h.simple, ClassifyHeader(e.header), worst });
			Within("lighting: decoded against the form", worst, 1.0e-2, "max |a - b| / max(|b|, 1e-3) over 210 pairs");
		}
		return rows;
	}

	// The Fresnel and Frame extensions (OP9.5b): THIN_FILM and ANISOTROPY on one closure (the table, two extensions), alone and
	// with a glint. Their words come back exactly (word 0's strength bits aside) and the decoded record, lit with its extensions by
	// SlabSurfaceModel (each interface's factor), lights within the record's tolerance of the original. Each extension changes the
	// lighting, and at strength 0 or at weight 0 (factor 0, anisotropy 0) it lights as the base alone.
	void TestTypedExtensions() {
		const SlabTables tables = BuildSlabTables();
		const auto pairs = Pairs();
		const auto words = [](const ExtensionKindModel& kind, std::vector<double> parameters, double strength) {
			RecordExtension e;
			e.kind = kind.Id();
			e.words = kind.Encode(parameters);
			e.strength = strength;
			return e;
		};
		const auto surfaceOf = [&](const SlabParameters& p, Vec3 normal, const std::vector<RecordExtension>& extensions) {
			EvaluatedSurface surface;
			surface.closures.push_back(MakeSlabClosure(p, normal));
			for (const RecordExtension& r : extensions) {
				if (r.kind == ExtensionKind::Glint) {
					surface.extensions.push_back(MakeGlintExtension(GlintContextOf(r), 0, r.strength));
					continue;
				}
				SurfaceExtension e;
				e.kind = r.kind;
				e.payload = KindOf(r.kind).PayloadOf(r.words);
				e.closure = 0;
				e.strength = r.strength;
				surface.extensions.push_back(e);
			}
			return SlabSurfaceModel(tables, surface);
		};
		const auto worst = [&](const SlabSurfaceModel& a, const SlabSurfaceModel& b) {
			double w = 0.0;
			for (const auto& [l, v] : pairs) {
				const Vec3 x = a.Evaluate(l, v).Total(), y = b.Evaluate(l, v).Total();
				for (int c = 0; c < 3; ++c) w = (std::max)(w, std::abs(x[c] - y[c]) / (std::max)(std::abs(y[c]), 1.0e-3));
			}
			return w;
		};
		SlabParameters metal;
		metal.diffuseAlbedo = Splat(0.0);
		metal.f0 = { 0.95, 0.64, 0.54 };
		metal.roughness = 0.35;
		SlabParameters dielectric;
		dielectric.diffuseAlbedo = { 0.4, 0.3, 0.2 };
		dielectric.f0 = Splat(0.04);
		dielectric.roughness = 0.5;
		const Vec3 normal = Normalize({ 0.2, -0.1, 1.0 });
		const Vec3 tangent = Normalize({ 1.0, 0.3, -0.2 });
		int cases = 0;
		for (const SlabParameters& p : { metal, dielectric }) {
			for (int variant = 0; variant < 3; ++variant) {
				std::vector<RecordExtension> extensions;
				if (variant != 1) extensions.push_back(words(ThinFilmExtension(), { 0.9, 380.0, 1.4 }, 1.0));
				if (variant != 0) extensions.push_back(words(AnisotropyExtension(), { 0.8, tangent.x, tangent.y, tangent.z }, 1.0));
				RecordSurface s;
				NormalFormClosure c;
				c.parameters = p;
				c.weight = 1.0;
				s.form.closures = { c };
				s.extras.resize(1);
				s.extras[0].normal = normal;
				s.extras[0].extensions = extensions;
				const EncodedSurface e = EncodeSurface(s);
				Require(DecodeRecordHeader(e.header).extensionTable, "a Fresnel or Frame extension is stored in the table");
				const RecordSurface d = DecodeSurface(e.header, e.guide, e.record);
				Require(d.extras.size() == 1 && d.extras[0].extensions.size() == extensions.size(), "typed extensions: count round trip");
				for (size_t x = 0; x < extensions.size(); ++x) {
					const RecordExtension& de = d.extras[0].extensions[x];
					Require(de.kind == extensions[x].kind, "typed extensions: kind round trip (in order)");
					KindWords expected = extensions[x].words;
					expected[0] &= 0x03ffffffu;
					Require(de.words == expected, "typed extensions: words round trip");
					Within("extension: strength", std::abs(de.strength - extensions[x].strength), 0.5 / 63.0 + 1.0e-12, "unorm6: 1/126");
				}
				const SlabSurfaceModel original = surfaceOf(p, normal, extensions);
				const SlabSurfaceModel decoded = surfaceOf(d.form.closures[0].parameters, d.extras[0].normal, d.extras[0].extensions);
				Within("lighting: typed extensions decoded against the original", worst(decoded, original), 1.0e-2,
					"max |a - b| / max(|b|, 1e-3) over 210 pairs");
				// Each extension changes the lighting; at strength 0, or at weight 0, it is the base alone.
				const SlabSurfaceModel base = surfaceOf(p, normal, {});
				Require(worst(original, base) > 0.05, "typed extensions change the lighting");
				std::vector<RecordExtension> off = extensions;
				for (RecordExtension& x : off) x.strength = 0.0;
				Require(worst(surfaceOf(p, normal, off), base) < 1.0e-12, "typed extensions at strength 0 light as the base");
				std::vector<RecordExtension> zero;
				if (variant != 1) zero.push_back(words(ThinFilmExtension(), { 0.0, 380.0, 1.4 }, 1.0));
				if (variant != 0) zero.push_back(words(AnisotropyExtension(), { 0.0, tangent.x, tangent.y, tangent.z }, 1.0));
				Require(worst(surfaceOf(p, normal, zero), base) < 1.0e-12, "typed extensions at weight 0 light as the base");
				++cases;
			}
		}
		// With a glint on the same closure: the glint, then the thin film (two extensions, the table), at strengths unorm6 holds.
		{
			GlintContext g;
			g.cell = { 17, 5 };
			g.fraction = { 0.3, 0.6 };
			g.level = 7;
			g.blend = 0.5;
			g.sigma = { 0.8, 0.1, 0.7 };
			g.microRoughness = 0.05;
			RecordSurface s;
			NormalFormClosure c;
			c.parameters = metal;
			s.form.closures = { c };
			s.extras.resize(1);
			s.extras[0].normal = normal;
			s.extras[0].extensions = { MakeGlintRecordExtension(g, 42.0 / 63.0), words(ThinFilmExtension(), { 1.0, 520.0, 1.3 }, 21.0 / 63.0) };
			const EncodedSurface e = EncodeSurface(s);
			const RecordSurface d = DecodeSurface(e.header, e.guide, e.record);
			Require(d.extras[0].extensions.size() == 2 && d.extras[0].extensions[1].kind == ThinFilmExtension().Id(), "glint and thin film round trip");
			Within("lighting: typed extensions decoded against the original",
				worst(surfaceOf(d.form.closures[0].parameters, d.extras[0].normal, d.extras[0].extensions), surfaceOf(metal, normal, s.extras[0].extensions)),
				1.0e-2, "max |a - b| / max(|b|, 1e-3) over 210 pairs");
			++cases;
		}
		// A Fresnel or Frame factor scales the single-scattering lobe only; the compensation lobe and the diffuse come
		// from the closure with the extension baked. A white furnace (F0 = F90 = 1, no diffuse) under a strong anisotropy keeps
		// its energy near 1, and a white dielectric (diffuse albedo 1) under a film reflects no more than it receives.
		{
			const auto albedo = [&](const SlabSurfaceModel& m, Vec3 v) {
				// Cosine-weighted stratified directions: E = pi / N sum f cos / cos = mean of pi f.
				constexpr int kSide = 96;
				double sum = 0.0;
				for (int a = 0; a < kSide; ++a) {
					for (int b = 0; b < kSide; ++b) {
						const double u0 = (a + 0.5) / kSide, u1 = (b + 0.5) / kSide;
						const double r = std::sqrt(u0), phi = 2.0 * kPi * u1;
						const Vec3 l{ r * std::cos(phi), r * std::sin(phi), std::sqrt((std::max)(1.0 - u0, 0.0)) };
						if (l.z <= 1.0e-6) continue;
						sum += m.Evaluate(l, v).Total().x / l.z;
					}
				}
				return kPi * sum / (kSide * kSide);
			};
			SlabParameters white;
			white.diffuseAlbedo = Splat(0.0);
			white.f0 = Splat(1.0);
			white.f90 = Splat(1.0);
			white.roughness = 0.6;
			const Vec3 n{ 0.0, 0.0, 1.0 };
			const SlabSurfaceModel plain = surfaceOf(white, n, {});
			const SlabSurfaceModel stretched = surfaceOf(white, n, { words(AnisotropyExtension(), { 0.9, 1.0, 0.0, 0.0 }, 1.0) });
			// The old rule: the anisotropic factor on the base's whole specular, compensation lobe included.
			const RecordExtension stretchWords = words(AnisotropyExtension(), { 0.9, 1.0, 0.0, 0.0 }, 1.0);
			SurfaceExtension stretch;
			stretch.kind = stretchWords.kind;
			stretch.payload = KindOf(stretchWords.kind).PayloadOf(stretchWords.words);
			stretch.strength = 1.0;
			const LocalFrame turned = AnisotropyExtension().TangentFrame(stretch, MakeLocalFrame(n));
			const auto stretchedBefore = [&](Vec3 v) {
				constexpr int kSide = 96;
				double sum = 0.0;
				for (int a = 0; a < kSide; ++a) {
					for (int b = 0; b < kSide; ++b) {
						const double u0 = (a + 0.5) / kSide, u1 = (b + 0.5) / kSide;
						const double r = std::sqrt(u0), phi = 2.0 * kPi * u1;
						const Vec3 l{ r * std::cos(phi), r * std::sin(phi), std::sqrt((std::max)(1.0 - u0, 0.0)) };
						if (l.z <= 1.0e-6) continue;
						const double m = AnisotropyExtension().FrameModulation(stretch, white.roughness * white.roughness, turned.ToLocal(l), turned.ToLocal(v));
						sum += plain.Evaluate(l, v).specular.x * m / l.z;
					}
				}
				return kPi * sum / (kSide * kSide);
			};
			double worstPlain = 0.0, worstStretched = 0.0, worstBefore = 0.0;
			for (const double mu : { 0.3, 0.6, 0.95 }) {
				const Vec3 v{ std::sqrt(1.0 - mu * mu), 0.0, mu };
				worstPlain = (std::max)(worstPlain, std::abs(albedo(plain, v) - 1.0));
				worstStretched = (std::max)(worstStretched, std::abs(albedo(stretched, v) - 1.0));
				worstBefore = (std::max)(worstBefore, std::abs(stretchedBefore(v) - 1.0));
			}
			std::printf("extension furnace: |E - 1| isotropic %.4f, anisotropy 0.9 %.4f (factor on the whole specular %.4f)\n", worstPlain, worstStretched, worstBefore);
			Within("a white furnace under anisotropy keeps its energy", worstStretched, 0.06, "the RMS bake's compensation");
			SlabParameters dielectric1;
			dielectric1.diffuseAlbedo = Splat(1.0);
			dielectric1.f0 = Splat(0.04);
			dielectric1.roughness = 0.4;
			const SlabSurfaceModel film = surfaceOf(dielectric1, n, { words(ThinFilmExtension(), { 1.0, 380.0, 1.6 }, 1.0) });
			// Under the old rule the factor scaled the base's whole specular and the diffuse kept the base's complement.
			const SlabSurfaceModel bare = surfaceOf(dielectric1, n, {});
			const RecordExtension filmWords = words(ThinFilmExtension(), { 1.0, 380.0, 1.6 }, 1.0);
			SurfaceExtension filmExtension;
			filmExtension.kind = filmWords.kind;
			filmExtension.payload = KindOf(filmWords.kind).PayloadOf(filmWords.words);
			filmExtension.strength = 1.0;
			const auto before = [&](Vec3 v) {
				constexpr int kSide = 96;
				double sum = 0.0;
				for (int a = 0; a < kSide; ++a) {
					for (int b = 0; b < kSide; ++b) {
						const double u0 = (a + 0.5) / kSide, u1 = (b + 0.5) / kSide;
						const double r = std::sqrt(u0), phi = 2.0 * kPi * u1;
						const Vec3 l{ r * std::cos(phi), r * std::sin(phi), std::sqrt((std::max)(1.0 - u0, 0.0)) };
						if (l.z <= 1.0e-6) continue;
						const SurfaceResponse f = bare.Evaluate(l, v);
						const Vec3 h = Normalize(l + v);
						const Vec3 x = ThinFilmExtension().FresnelFactor(filmExtension, Splat(0.04), Splat(1.0), std::clamp(Dot(l, h), 0.0, 1.0));
						sum += (f.specular.x * x.x + f.diffuse.x) / l.z;
					}
				}
				return kPi * sum / (kSide * kSide);
			};
			double most = 0.0, mostBefore = 0.0;
			for (const double mu : { 0.2, 0.5, 0.9 }) {
				const Vec3 v{ std::sqrt(1.0 - mu * mu), 0.0, mu };
				most = (std::max)(most, albedo(film, v));
				mostBefore = (std::max)(mostBefore, before(v));
			}
			std::printf("film over a white dielectric: largest E %.4f (factor on the whole specular %.4f)\n", most, mostBefore);
			Within("a film over a white dielectric reflects about what it receives", (std::max)(most - 1.0, 0.0), 0.03,
				"3%: the diffuse's complement is the baked closure's (Schlick at the film's average F), not the film's own albedo per direction");
		}
		// A Fresnel or Frame extension on a Fuzz closure is refused, as a Distribution one is.
		{
			RecordSurface s;
			NormalFormClosure c;
			c.parameters.kind = ClosureKind::Fuzz;
			s.form.closures = { c };
			s.extras.resize(1);
			s.extras[0].extensions = { words(AnisotropyExtension(), { 0.5 }, 1.0) };
			bool refused = false;
			try {
				EncodeSurface(s);
			} catch (const std::invalid_argument&) {
				refused = true;
			}
			Require(refused, "a Frame extension on a Fuzz closure is refused");
		}
		{
			// OP10.1 (W157): the surface samples an anisotropic lobe's own visible normals (bounded spherical caps in the turned
			// frame). The pdf integrates to 1, the samples estimate the quadrature albedo, and at equal samples the variance falls
			// against the sampler it replaces (Heitz's isotropic visible normals at the RMS-baked roughness).
			SlabParameters metal;
			metal.diffuseAlbedo = Splat(0.0);
			metal.f0 = Splat(0.9);
			metal.f90 = Splat(1.0);
			const Vec3 n{ 0.0, 0.0, 1.0 };
			double worstNorm = 0.0, worstBias = 0.0, worstRatio = 0.0, bestRatio = 1.0e9;
			std::mt19937_64 rng(1234);
			std::uniform_real_distribution<double> uniform(0.0, 1.0);
			for (const double roughness : { 0.3, 0.6, 0.9 }) {
				for (const double strength : { 0.5, 0.9 }) {
					metal.roughness = roughness;
					const SlabSurfaceModel model = surfaceOf(metal, n, { words(AnisotropyExtension(), { strength, 1.0, 0.3, 0.0 }, 1.0) });
					const SurfaceClosure baked = model.BakedClosure(0);
					const double bakedRoughness = KindOf(baked).Shape(model.Tables(), baked).roughness;
					const double alphaRms = bakedRoughness * bakedRoughness;
					const LocalFrame frame = MakeLocalFrame(n);
					for (const double mu : { 0.3, 0.7, 0.95 }) {
						for (const double azimuth : { 0.0, 1.3 }) {
							const double st = std::sqrt(1.0 - mu * mu);
							const Vec3 v{ st * std::cos(azimuth), st * std::sin(azimuth), mu };
							constexpr int kZ = 512, kPhi = 1024;
							double norm = 0.0, quadrature = 0.0;
							for (int a = 0; a < kZ; ++a) {
								for (int b = 0; b < kPhi; ++b) {
									const double z = 1.0 - 2.0 * (a + 0.5) / kZ, phi = 2.0 * kPi * (b + 0.5) / kPhi;
									const double r = std::sqrt((std::max)(1.0 - z * z, 0.0));
									const Vec3 l{ r * std::cos(phi), r * std::sin(phi), z };
									norm += model.Pdf(l, v);
									if (z > 0.0) quadrature += model.Evaluate(l, v).Total().x;
								}
							}
							const double cell = 4.0 * kPi / (double(kZ) * kPhi);
							norm *= cell;
							quadrature *= cell;
							worstNorm = (std::max)(worstNorm, std::abs(norm - 1.0));
							constexpr int kSamples = 8192;
							double sumNew = 0.0, sumSqNew = 0.0, sumOld = 0.0, sumSqOld = 0.0;
							for (int k = 0; k < kSamples; ++k) {
								const Vec3 u{ uniform(rng), uniform(rng), uniform(rng) };
								const SurfaceSample s = model.Sample(v, u);
								const double w = s.valid ? s.value.x : 0.0;
								sumNew += w;
								sumSqNew += w * w;
								const Vec3 vl = frame.ToLocal(v);
								const Vec3 h = SampleGgxVisibleNormal(vl, alphaRms, u.x, u.y);
								const Vec3 ll = h * (2.0 * Dot(vl, h)) - vl;
								const double pdf = GgxReflectionPdf(alphaRms, ll, vl);
								const double old = ll.z > 0.0 && pdf > 0.0 ? model.Evaluate(frame.ToWorld(ll), v).Total().x / pdf : 0.0;
								sumOld += old;
								sumSqOld += old * old;
							}
							const double meanNew = sumNew / kSamples, varNew = sumSqNew / kSamples - meanNew * meanNew;
							const double meanOld = sumOld / kSamples, varOld = sumSqOld / kSamples - meanOld * meanOld;
							worstBias = (std::max)(worstBias, std::abs(meanNew - quadrature) / (std::sqrt(varNew / kSamples) * 4.0 + 2.0e-3));
							if (strength >= 0.9) {
								const double ratio = varNew / (std::max)(varOld, 1.0e-12);
								worstRatio = (std::max)(worstRatio, ratio);
								if (std::getenv("SLAB_SAMPLING_TABLE")) std::printf("  r %.1f s %.1f mu %.2f az %.1f: E %.4f var new %.4g old %.4g\n", roughness, strength, mu, azimuth, quadrature, varNew, varOld);
								bestRatio = (std::min)(bestRatio, ratio);
							}
						}
					}
				}
			}
			std::printf("anisotropic sampling: |1 - int pdf| %.4f, bias %.3f of 4 sigma + 0.002, variance against the isotropic match at "
						"strength 0.9 %.3f to %.3fx\n", worstNorm, worstBias, bestRatio, worstRatio);
			Within("the anisotropic sampler's pdf integrates to 1", worstNorm, 1.0e-2, "the sphere grid");
			Within("the anisotropic sampler estimates the albedo", worstBias, 1.0, "4 sigma");
			Within("the anisotropic sampler lowers the variance", worstRatio, 1.0, "the isotropic match's variance");
		}
		// F82 (OP10.2): the model's definition (the tint at mu = 1/7, OpenPBR eq. 67's closed-form average), Bake's average, and image
		// light's factor from the table's pre-integrated term against a quadrature of the lobe; the lobe-filtered factor THIN_FILM
		// uses (the interface's default) is measured beside it, the reason F82 has a table term of its own.
		{
			const ExtensionKindModel& f82 = F82Extension();
			double worstDefinition = 0.0, worstAverage = 0.0, worstImage = 0.0, worstFiltered = 0.0;
			const Vec3 golds[] = { { 1.0, 0.71, 0.29 }, { 0.95, 0.64, 0.54 }, { 0.3, 0.3, 0.3 } };
			const Vec3 tints[] = { { 0.6, 0.8, 0.9 }, { 0.2, 0.3, 0.5 }, { 1.0, 1.0, 1.0 } };
			for (const Vec3& f0 : golds)
				for (const Vec3& tintIn : tints) {
					const SurfaceExtension e = MakeF82Extension(tintIn);
					const Vec3 tint{ e.payload[0], e.payload[1], e.payload[2] };
					const Vec3 at = F82Fresnel(f0, Splat(1.0), tint, 5.0, 1.0 / 7.0);
					const double m = 6.0 / 7.0, m5 = m * m * m * m * m;
					double average[3] = {};
					constexpr int kSteps = 20000;
					for (int i = 0; i < kSteps; ++i) {
						const double mu = (i + 0.5) / kSteps;
						const Vec3 f = F82Fresnel(f0, Splat(1.0), tint, 5.0, mu);
						for (int c = 0; c < 3; ++c) average[c] += 2.0 * f[c] * mu / kSteps;
					}
					SlabParameters p;
					p.f0 = f0;
					p.f90 = Splat(1.0);
					p.roughness = 0.5;
					const SlabParameters baked = f82.Bake(e, 1.0, p);
					for (int c = 0; c < 3; ++c) {
						worstDefinition = (std::max)(worstDefinition, std::abs(at[c] - tint[c] * (f0[c] + (1.0 - f0[c]) * m5)));
						const double a = (f0[c] + (1.0 - f0[c]) * m5) * (1.0 - tint[c]) * 7.0 / (m5 * m);
						const double closed = f0[c] + (1.0 - f0[c]) / 21.0 - a / 126.0;
						worstAverage = (std::max)({ worstAverage, std::abs(average[c] - closed), std::abs(baked.f0[c] + (1.0 - baked.f0[c]) / 21.0 - closed) });
					}
					for (double roughness : { 0.1, 0.3, 0.6, 0.9 })
						for (double muV : { 0.1, 0.3, 0.6, 0.95 }) {
							const double alpha = PerceptualRoughnessToAlpha(roughness);
							const Vec3 v = DirectionFromCosine(muV);
							const double g1v = SmithG1(alpha, v.z);
							Vec3 exact, schlick;
							constexpr uint32_t kGrid = 256;
							for (uint32_t j = 0; j < kGrid; ++j)
								for (uint32_t i = 0; i < kGrid; ++i) {
									const double t = (i + 0.5) / kGrid, rim = 1.0 - t;
									const Vec3 h = SampleGgxVisibleNormal(v, alpha, 1.0 - rim * rim * rim * rim, (j + 0.5) / kGrid);
									const double vh = Dot(v, h);
									const Vec3 l = h * (2.0 * vh) - v;
									if (l.z <= 0.0) continue;
									const double w = SmithG2HeightCorrelated(alpha, l.z, v.z) / g1v * 4.0 * rim * rim * rim;
									exact += F82Fresnel(f0, Splat(1.0), tint, 5.0, vh) * w;
									const double q = 1.0 - std::clamp(vh, 0.0, 1.0);
									schlick += (f0 + (Splat(1.0) - f0) * ((q * q) * (q * q) * q)) * w;
								}
							const double n = double(kGrid) * kGrid;
							const Vec3 image = f82.ImageFactor(e, f0, Splat(1.0), muV, roughness);
							const Vec3 filtered = f82.ExtensionKindModel::ImageFactor(e, f0, Splat(1.0), muV, roughness);
							for (int c = 0; c < 3; ++c) {
								// As albedo: the factor's error times Schlick's albedo.
								const double s = schlick[c] / n, x = exact[c] / n;
								worstImage = (std::max)(worstImage, std::abs(image[c] * s - x));
								worstFiltered = (std::max)(worstFiltered, std::abs(filtered[c] * s - x));
							}
						}
				}
			std::printf("F82: tint at 1/7 %.2g, average against OpenPBR eq. 67 %.2g, image albedo %.4f (the lobe-filtered factor: %.4f)\n",
				worstDefinition, worstAverage, worstImage, worstFiltered);
			Within("F82's tint is F at 1/7 over Schlick's", worstDefinition, 1.0e-12, "exact");
			Within("F82's average and Bake match OpenPBR eq. 67", worstAverage, 1.0e-4, "quadrature");
			Within("F82's image factor matches the lobe's quadrature", worstImage, 2.0e-3, "the table's bilinear error");
		}
		// INTERIOR (OP10.4): the interior header bit exactly when a closure carries one, the words back as stored, the payload
		// within the codes' 0.2%, and the lighting unchanged by it (an Interior extension shapes no reflection), beside a Fresnel one
		// or alone, on either base.
		{
			int interiors = 0;
			const SurfaceInterior medium{ { 0.5, 2.0, 8.0 }, { 30.0, 25.0, 12.0 }, 0.8, false };
			for (const SlabParameters& p : { metal, dielectric }) {
				for (int variant = 0; variant < 3; ++variant) {
					std::vector<RecordExtension> extensions;
					if (variant != 0) extensions.push_back(words(F82Extension(), { 0.6, 0.8, 0.9 }, 1.0));
					if (variant != 2) {
						extensions.push_back(words(InteriorExtension(), { medium.sigmaA.x, medium.sigmaA.y, medium.sigmaA.z, medium.sigmaS.x,
																		  medium.sigmaS.y, medium.sigmaS.z, medium.g, 0.0 },
							variant == 1 ? 0.5 : 1.0));
					}
					RecordSurface s;
					NormalFormClosure c;
					c.parameters = p;
					c.weight = 1.0;
					s.form.closures = { c };
					s.extras.resize(1);
					s.extras[0].normal = normal;
					s.extras[0].extensions = extensions;
					const EncodedSurface e = EncodeSurface(s);
					Require(DecodeRecordHeader(e.header).interior == (variant != 2), "the interior bit exactly when a closure carries an interior");
					Require(DecodeRecordHeader(e.header).layoutVersion == kRecordLayoutVersion && kRecordLayoutVersion == 11u, "interior: layout 11");
					const RecordSurface d = DecodeSurface(e.header, e.guide, e.record);
					Require(d.extras.size() == 1 && d.extras[0].extensions.size() == extensions.size(), "interior: count round trip");
					for (size_t x = 0; x < extensions.size(); ++x) {
						KindWords expected = extensions[x].words;
						expected[0] &= 0x03ffffffu;
						Require(d.extras[0].extensions[x].kind == extensions[x].kind && d.extras[0].extensions[x].words == expected, "interior: words round trip");
						if (extensions[x].kind != InteriorExtension().Id()) continue;
						SurfaceExtension se;
						se.kind = extensions[x].kind;
						se.payload = InteriorExtension().PayloadOf(d.extras[0].extensions[x].words);
						se.strength = d.extras[0].extensions[x].strength;
						const SurfaceInterior m = InteriorExtension().Interior(se);
						for (int ch = 0; ch < 3; ++ch) {
							Within("interior: absorption", std::abs(m.sigmaA[ch] - medium.sigmaA[ch]) / medium.sigmaA[ch], 2.0e-3, "16-bit codes: 0.2%");
							Within("interior: scattering", std::abs(m.sigmaS[ch] - medium.sigmaS[ch]) / medium.sigmaS[ch], 2.0e-3, "16-bit codes: 0.2%");
						}
						Within("interior: anisotropy", std::abs(m.g - medium.g), 1.0 / 32767.0, "16 bits");
						const SurfaceInterior scaled = ScaledInterior(se);
						Within("interior: strength scales the coefficients", std::abs(scaled.sigmaS.x - se.strength * m.sigmaS.x), 1.0e-9, "exact");
					}
					std::vector<RecordExtension> without;
					for (const RecordExtension& r : extensions) {
						if (r.kind != InteriorExtension().Id()) without.push_back(r);
					}
					Within("interior: the lighting is the surface's without it", worst(surfaceOf(p, normal, extensions), surfaceOf(p, normal, without)), 1.0e-12,
						"exact");
					++interiors;
				}
			}
			std::printf("interior: %d cases (alone, with F82, at strength 0.5; F82 alone has no interior bit)\n", interiors);
		}
		// SUBSURFACE (OP10.6): the interior and subsurface bits, a words round trip, the medium against SlabSubsurface.h's double
		// conversion (OpenPBR's, within the 16-bit codes and float arithmetic), the weight within unorm9, A recovered from the stored
		// coefficients, and the lighting unchanged by it (the local fallback is the closure's own diffuse albedo).
		{
			int subsurfaces = 0;
			int simples = 0;
			const Vec3 albedo{ 0.8, 0.45, 0.3 };
			const Vec3 meanFreePath{ 0.01, 0.004, 0.002 };
			for (const SlabParameters& p : { metal, dielectric }) {
				for (const double g : { 0.0, 0.6 }) {
					const RecordExtension x = words(SubsurfaceExtension(), { 0.7, albedo.x, albedo.y, albedo.z, meanFreePath.x, meanFreePath.y, meanFreePath.z, g }, 1.0);
					RecordSurface s;
					NormalFormClosure c;
					c.parameters = p;
					c.weight = 1.0;
					s.form.closures = { c };
					s.extras.resize(1);
					s.extras[0].normal = normal;
					s.extras[0].extensions = { x };
					const EncodedSurface e = EncodeSurface(s);
					Require(DecodeRecordHeader(e.header).interior && DecodeRecordHeader(e.header).subsurface, "subsurface: the interior and subsurface bits");
					// Layout 11 (OP10.8, D149): a lone Slab closure whose only extension is SUBSURFACE is simple when the closure is,
					// its record the extension's one unit.
					RecordSurface plain = s;
					plain.extras[0].extensions.clear();
					Require(DecodeRecordHeader(e.header).simple == IsSimpleSurface(plain), "subsurface: simple exactly when the closure alone is");
					Require(!DecodeRecordHeader(e.header).simple || (e.record.size() == 4 && ClassifyHeader(e.header) == LightingClass::Simple),
						"subsurface: a simple pixel's record is the extension's one unit");
					Require(RecordWordCount(e.header, e.record) == e.record.size(), "subsurface: RecordWordCount reads the whole record");
					simples += DecodeRecordHeader(e.header).simple ? 1 : 0;
					const RecordSurface d = DecodeSurface(e.header, e.guide, e.record);
					Require(d.extras.size() == 1 && d.extras[0].extensions.size() == 1, "subsurface: count round trip");
					KindWords expected = x.words;
					expected[0] &= 0x03ffffffu;
					Require(d.extras[0].extensions[0].words == expected, "subsurface: words round trip");
					SurfaceExtension se;
					se.kind = x.kind;
					se.payload = SubsurfaceExtension().PayloadOf(d.extras[0].extensions[0].words);
					se.strength = d.extras[0].extensions[0].strength;
					const SurfaceInterior m = SubsurfaceExtension().Interior(se);
					for (int ch = 0; ch < 3; ++ch) {
						const SubsurfaceMedium want = SubsurfaceMediumFromOpenPbr(albedo[ch], meanFreePath[ch], g);
						Within("subsurface: scattering", std::abs(m.sigmaS[ch] - want.sigmaS) / want.sigmaS, 2.5e-3, "16-bit codes: 0.2%");
						Within("subsurface: absorption", std::abs(m.sigmaA[ch] - want.sigmaA) / want.sigmaA, 5.0e-3, "16-bit codes of a difference");
						Within("subsurface: A from the coefficients", std::abs(m.subsurfaceAlbedo[ch] - albedo[ch]), 5.0e-3, "the codes through van de Hulst");
					}
					Within("subsurface: weight", std::abs(m.subsurfaceWeight - 0.7), 0.5 / 511.0, "unorm9");
					Within("subsurface: anisotropy", std::abs(m.g - g), 1.0 / 32767.0, "16 bits");
					Require(!m.thinWalled, "subsurface: not thin-walled");
					Within("subsurface: the lighting is the surface's without it", worst(surfaceOf(p, normal, { x }), surfaceOf(p, normal, {})), 1.0e-12, "exact");
					++subsurfaces;
				}
			}
			std::printf("subsurface: %d cases, %d simple (layout 11)\n", subsurfaces, simples);
			Require(simples > 0, "subsurface: some case is a simple pixel");
		}
		// DIFFUSE_TRANSMISSION (OP10.5): the interior bit, a words round trip, weight within unorm16 and colour within its 10-bit codes,
		// and the model folding it as FoldDiffuseTransmission does by hand (rho_t = strength * weight * colour; the diffuse times
		// 1 - strength * weight), above and below the horizon.
		{
			int transmissions = 0;
			const double weight = 0.6;
			const Vec3 color{ 0.5, 0.8, 0.25 };
			for (const SlabParameters& p : { metal, dielectric }) {
				for (double strength : { 1.0, 0.5 }) {
					const RecordExtension x = words(DiffuseTransmissionExtension(), { weight, color.x, color.y, color.z }, strength);
					RecordSurface s;
					NormalFormClosure c;
					c.parameters = p;
					c.weight = 1.0;
					s.form.closures = { c };
					s.extras.resize(1);
					s.extras[0].normal = normal;
					s.extras[0].extensions = { x };
					const EncodedSurface e = EncodeSurface(s);
					Require(DecodeRecordHeader(e.header).interior, "diffuse transmission: the interior bit");
					const RecordSurface d = DecodeSurface(e.header, e.guide, e.record);
					Require(d.extras.size() == 1 && d.extras[0].extensions.size() == 1, "diffuse transmission: count round trip");
					KindWords expected = x.words;
					expected[0] &= 0x03ffffffu;
					Require(d.extras[0].extensions[0].kind == x.kind && d.extras[0].extensions[0].words == expected, "diffuse transmission: words round trip");
					SurfaceExtension se;
					se.kind = x.kind;
					se.payload = DiffuseTransmissionExtension().PayloadOf(d.extras[0].extensions[0].words);
					se.strength = d.extras[0].extensions[0].strength;
					const SurfaceInterior m = ScaledInterior(se);
					Require(m.thinWalled, "diffuse transmission: thin-walled");
					Within("diffuse transmission: weight", std::abs(m.diffuseTransmissionWeight - se.strength * weight), 1.0 / 65535.0 + 1.0e-3,
						"unorm16 and the 6-bit strength");
					for (int ch = 0; ch < 3; ++ch) {
						Within("diffuse transmission: colour", std::abs(m.diffuseTransmission[ch] / (std::max)(m.diffuseTransmissionWeight, 1.0e-9) - color[ch]),
							0.5 / 1023.0 + 1.0e-6, "10-bit codes");
					}
					const SlabSurfaceModel folded = surfaceOf(p, normal, { d.extras[0].extensions[0] }); // at the decoded strength
					EvaluatedSurface byHand;
					byHand.closures.push_back(FoldDiffuseTransmission(MakeSlabClosure(p, normal), m.diffuseTransmissionWeight, m.diffuseTransmission));
					const SlabSurfaceModel reference(tables, byHand);
					double w = worst(folded, reference);
					for (double lz : { -0.9, -0.4, -0.1 }) {
						const Vec3 l = Normalize({ 0.3, -0.2, lz }), v = Normalize({ -0.1, 0.4, 0.8 });
						const Vec3 a = folded.Evaluate(l, v).Total(), b = reference.Evaluate(l, v).Total();
						for (int ch = 0; ch < 3; ++ch) w = (std::max)(w, std::abs(a[ch] - b[ch]) / (std::max)(std::abs(b[ch]), 1.0e-3));
						Require(p.diffuseAlbedo.x == 0.0 || MinComponent(b) > 0.0, "diffuse transmission: light below the horizon passes");
					}
					Within("diffuse transmission: the model folds the extension", w, 1.0e-12, "exact");
					++transmissions;
				}
			}
			std::printf("diffuse transmission: %d cases (metal and dielectric bases, strength 1 and 0.5)\n", transmissions);
		}
		std::printf("typed extensions: %d cases (thin film, anisotropy, both, with a glint)\n", cases);
	}

	// The guide projection keeps today's meanings on today's surfaces (layout 2, D6): a coat over a base shows the coat's normal
	// and roughness and the base's colours; a fuzz lies on the interface beneath it.
	void TestGuideMeanings() {
		Builder t;
		const NodeId fuzz = t.b.Weight(t.Fuzz({ 0.9, 0.9, 0.9 }, 0.3), t.C(0.5));
		const NodeId coat = t.Coat(0.04, 0.12, { 1.0, 1.0, 1.0 }, 1.0e-3);
		const NodeId base = t.Dielectric({ 0.6, 0.2, 0.1 }, 0.7, 0.25);
		RecordSurface s{ t.Flatten(t.b.Layer(fuzz, t.b.Layer(coat, base, t.C(1.0e-3)), t.C(1.0e-3))) };
		s.extras.resize(3);
		// Canonical order: fuzz, coat, base. Give the coat a geometric normal and the base a mapped one.
		const Vec3 coatNormal = Normalize({ 0.1, 0.0, 1.0 });
		const Vec3 baseNormal = Normalize({ -0.3, 0.2, 1.0 });
		for (size_t i = 0; i < 3; ++i) {
			const ClosureKind k = s.form.closures[i].parameters.kind;
			s.extras[i].normal = k == ClosureKind::Fuzz || s.form.closures[i].parameters.hasMedium ? coatNormal : baseNormal;
		}
		const EncodedSurface e = EncodeSurface(s);
		const RecordSurface d = DecodeSurface(e.header, e.guide, e.record);
		Require(Angle(d.extras[1].normal, coatNormal) < 1.0e-3, "basis 0 is the coat's normal");
		Require(DecodeRecordHeader(e.header).extraBases == 1u, "two normals: one extra basis");
		Require(std::abs(HalfToFloat(e.guide.normalRoughness[3]) - 0.12) < 1.0e-3, "guide roughness is the coat's");
		Require(e.guide.baseColorOpacity[0] == uint8_t(std::lround(0.6 * 255.0)), "guide diffuse is the base's");
		Require(e.guide.specularAo[0] == uint8_t(std::lround(0.2 * 255.0)), "guide F0 is the base's (0.04)");
		Require(std::abs(HalfToFloat(e.guide.emissive[3]) - 0.25) < 1.0e-3, "guide diffuse roughness is the base's");
		const RecordHeader h = DecodeRecordHeader(e.header);
		Require(h.coverCount == 2 && h.fuzzCover && h.dielectricCover && !h.opaqueCover && h.stateSum, "covers and state-sum bit");
	}

	void TestRejections() {
		const auto throws = [](const RecordSurface& s) {
			try {
				EncodeSurface(s);
			} catch (const std::invalid_argument&) {
				return true;
			}
			return false;
		};
		RecordSurface five;
		// Mix chain of five closures.
		for (uint32_t i = 0; i < 5; ++i) {
			NormalFormClosure c;
			c.weight = 0.2;
			for (uint32_t s = 0; s < (std::min)(i + 1, 4u); ++s) {
				c.path.push_back({ s, uint8_t(s == i ? 0 : 1) });
			}
			five.form.closures.push_back(c);
		}
		for (uint32_t s = 0; s < 4; ++s) {
			five.form.splits.push_back({ SplitKind::Mix, 1.0 - 0.2 * s });
		}
		Require(throws(five), "five closures are rejected");
		RecordSurface bases = five;
		bases.form.closures.resize(4);
		bases.form.closures[3].path.pop_back();
		bases.form.splits.resize(3);
		bases.extras.resize(4);
		Require(!throws(bases), "four closures, one normal, encode");
		for (size_t i = 0; i < 4; ++i) {
			bases.extras[i].normal = Normalize({ 0.1 * double(i), 0.0, 1.0 });
		}
		Require(!throws(bases), "four normals: three extra bases encode");
		Require(Bounds().size() > 0, "bounds recorded");
	}

	// Pool addressing (OD4): bins of different record sizes, bases from a scan of whole blocks; word k of a block's 32 records
	// is one contiguous run; every record word has its own address.
	void TestPoolAddressing() {
		struct Bin {
			uint32_t count;
			uint32_t words;
		};
		const std::vector<Bin> bins{ { 1, 5 }, { 31, 8 }, { 32, 20 }, { 33, 12 }, { 100, 3 }, { 0, 24 }, { 65, 1 } };
		uint32_t base = 0;
		std::set<uint32_t> used;
		for (const Bin& bin : bins) {
			Require(base % kRecordBlockRecords == 0, "bin bases are aligned to 32 words and 32 records");
			for (uint32_t i = 0; i < bin.count; ++i) {
				const uint32_t offset = RecordOffset(base, i, bin.words);
				for (uint32_t k = 0; k < bin.words; ++k) {
					const uint32_t address = RecordWordAddress(offset, k);
					Require(address >= base && address < base + BinWords(bin.count, bin.words), "inside its bin");
					Require(used.insert(address).second, "every record word has its own address");
					// Word-major: word k of record i sits beside word k of record i + 1 within a block.
					if ((i & 31u) != 31u && i + 1 < bin.count) {
						Require(RecordWordAddress(RecordOffset(base, i + 1, bin.words), k) == address + 1, "word-major block");
					}
				}
			}
			base += BinWords(bin.count, bin.words);
		}
	}

	// Record sizes for the OD5 budgets (Materials_Storage_Layout.md §7). Shapes are written as fit outputs would be.
	struct SizeCase {
		const char* budget;
		const char* shape;
		uint32_t closures;
		uint32_t slab;
		uint32_t fuzz;
		uint32_t registered;
		uint32_t extraBases;
		uint32_t glints;
		uint32_t registered8 = 0;     // registered kinds of 32 B records (registered counts 16 B ones)
		uint32_t extensionUnits = 0;  // units of extensions other than glints; any makes the table
	};
	uint32_t RecordBytes(const SizeCase& c) {
		const uint32_t words = c.closures + c.slab * kRecordSlabWords + c.fuzz * kRecordFuzzWords + c.registered * (kRecordSlabWords + 4)
			+ c.registered8 * (kRecordSlabWords + 8) + c.extraBases * kRecordBasisWords + c.glints * kRecordGlintWords + c.extensionUnits * 4
			+ (c.extensionUnits > 0 ? kRecordExtensionTableWords : 0);
		return words * 4u;
	}

	void PrintSizes() {
		const SizeCase cases[] = {
			{ "any", "simple: one Slab, derived F90, no variant", 0, 0, 0, 0, 0, 0 },
			{ "1/0", "one Slab, free F90", 1, 1, 0, 0, 0, 0 },
			{ "1/0", "one Slab + glint", 1, 1, 0, 0, 0, 1 },
			{ "1/0", "one registered kind", 1, 0, 0, 1, 0, 0 },
			{ "1/0", "worst: registered kind + glint", 1, 0, 0, 1, 0, 1 },
			{ "2/1", "Mix(slab, slab), one normal", 2, 2, 0, 0, 0, 0 },
			{ "2/1", "coat over slab (coat normal unbent: 2 normals)", 2, 2, 0, 0, 1, 0 },
			{ "2/1", "fuzz over slab", 2, 1, 1, 0, 0, 0 },
			{ "2/1", "coat over slab + glint", 2, 2, 0, 0, 1, 1 },
			{ "2/1", "worst: 2 registered + 1 extra basis + 2 glints", 2, 0, 0, 2, 1, 2 },
			{ "4/2", "coat over Mix(a, b), 2 normals", 3, 3, 0, 0, 1, 0 },
			{ "4/2", "fuzz over coat over Mix(a, b), 2 normals", 4, 3, 1, 0, 1, 0 },
			{ "4/2", "four Slabs, one normal", 4, 4, 0, 0, 0, 0 },
			{ "4/2", "four Slabs, 2 normals", 4, 4, 0, 0, 1, 0 },
			{ "4/2", "four Slabs, 4 normals", 4, 4, 0, 0, 3, 0 },
			{ "4/2", "four Slabs, 2 normals, one glint", 4, 4, 0, 0, 1, 1 },
			{ "4/2", "worst built-in: four Slabs, 4 normals, 4 glints", 4, 4, 0, 0, 3, 4 },
			{ "4/2", "four registered, 4 normals, 4 glints", 4, 0, 0, 4, 3, 4 },
			{ "1/0", "one Slab + one-unit extension (table)", 1, 1, 0, 0, 0, 0, 0, 1 },
			{ "1/0", "one 32 B registered kind + glint + two-unit extension", 1, 0, 0, 0, 0, 1, 1, 2 },
			{ "4/2", "worst: four 32 B registered, 4 normals, 4 two-unit extensions", 4, 0, 0, 0, 3, 0, 4, 8 },
		};
		std::printf("\n| Budget | Shape | Record bytes |\n|---|---|---|\n");
		for (const SizeCase& c : cases) {
			std::printf("| %s | %s | %u |\n", c.budget, c.shape, RecordBytes(c));
		}
	}

} // namespace

int main() {
	try {
		RegisterTestKinds();
		TestHeader();
		TestSimplePixel();
		TestRecordFields();
		const std::vector<LightRow> rows = TestLighting();
		TestTypedExtensions();
		TestGuideMeanings();
		TestRejections();
		TestPoolAddressing();

		std::printf("| Field | Bound | Worst measured | Encoding |\n|---|---|---|---|\n");
		for (const auto& [key, b] : Bounds()) {
			std::printf("| %s | %.3g | %.3g | %s |\n", key.c_str(), b.limit, b.worst, b.what.c_str());
		}
		static const char* kClass[] = { "background", "domain", "simple", "small", "general" };
		std::printf("\n| Fixture | Closures | Covers | Record bytes | Class | Lighting error |\n|---|---|---|---|---|---|\n");
		for (const LightRow& r : rows) {
			std::printf("| %s | %u | %u | %u | %s | %.2g |\n", r.name.c_str(), r.closures, r.covers, r.words * 4u, kClass[static_cast<int>(r.cls)], r.error);
		}
		PrintSizes();
		std::printf("\nSlabRecordTests: all passed\n");
		return 0;
	} catch (const std::exception& e) {
		std::printf("SlabRecordTests FAILED: %s\n", e.what());
		return 1;
	}
}
