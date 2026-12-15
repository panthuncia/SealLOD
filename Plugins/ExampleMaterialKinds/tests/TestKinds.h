#pragma once
// Test-only slab kinds (OP8.1): TEST_RIPPLE (id 30), a two-unit Distribution extension (S = 1 + a cos(k phi_h), mean 1 under any
// isotropic D), and TEST_VEIL (id 31), a closure kind with a 32-byte record and its own cover role (a grey veil transmitting T
// one way). TEST_VEIL's BSDF is Lambertian, so it reads no table: NormalFormModel and the composer hand a registered kind the
// fuzz table alone (SlabNormalForm.cpp, SlabCompose.cpp FuzzTables). SlabKindGenericTests checks them on the CPU; BasicRenderer's SlabKindGenericGpuTests and MaterialsSurfaceGpuTests
// register them and compare their HLSL twins (TestKinds/testRipple.hlsli, TestKinds/testVeil.hlsli beside this file) on WARP.

#include <SlabCore/SlabKinds.h>
#include <SlabCore/SlabSurface.h>
#include <SlabCore/SlabTables.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <span>
#include <vector>

namespace test_kinds {

	using namespace slab;

	// TEST_RIPPLE: S(h) = 1 + a cos(k phi_h); payload p0 = (a, k). Two units: words 0-3 hold a, words 4-7 k (as floats; word 0's
	// strength bits are the encoder's, so a is stored in word 1).
	class TestRippleExtension final : public ExtensionKindModel {
	public:
		ExtensionKind Id() const override { return static_cast<ExtensionKind>(30); }
		std::string_view Name() const override { return "TEST_RIPPLE"; }
		std::string_view HlslType() const override { return "SlabExtensionTestRipple"; }
		std::string_view HlslInclude() const override { return "TestKinds/testRipple.hlsli"; }
		uint32_t Units() const override { return 2; }
		std::vector<KindRecordInput> ParameterInputs() const override { return { { "amplitude", 1, false, { 0.5, 0, 0, 0 } }, { "frequency", 1, false, { 3.0, 0, 0, 0 } } }; }
		KindWords Encode(std::span<const double> p) const override {
			const float a = float(std::clamp(p.size() > 0 ? p[0] : 0.5, 0.0, 1.0));
			const float k = float(std::round(std::clamp(p.size() > 1 ? p[1] : 3.0, 1.0, 16.0)));
			return { 0u, std::bit_cast<uint32_t>(a), 0u, 0u, std::bit_cast<uint32_t>(k), 0u, 0u, 0u };
		}
		KindPayload PayloadOf(const KindWords& w) const override {
			return { double(std::bit_cast<float>(w[1])), double(std::bit_cast<float>(w[4])), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
		}
		double Modulation(const SurfaceExtension& e, double, Vec3 h, const LocalFrame&) const override {
			if (h.z <= 0.0) return 0.0;
			return 1.0 + e.payload[0] * std::cos(e.payload[1] * std::atan2(h.y, h.x));
		}
		std::vector<SurfaceExtension> ExampleExtensions() const override {
			SurfaceExtension e;
			e.kind = Id();
			e.payload = PayloadOf(Encode(std::vector<double>{ 0.8, 4.0 }));
			return { e };
		}
	};

	// TEST_VEIL's cover: tau(mu) = T one way, no interreflection; payload p0.x = T.
	class TestVeilCover final : public CoverKindModel {
	public:
		CoverKind Id() const override { return static_cast<CoverKind>(31); }
		std::string_view Name() const override { return "TEST_VEIL"; }
		std::string_view HlslType() const override { return "SlabCoverTestVeil"; }
		std::string_view HlslInclude() const override { return "TestKinds/testVeil.hlsli"; }
		Vec3 Transmission(const SlabTables&, const SurfaceCover& c, double) const override { return Splat(std::clamp(c.payload[0], 0.0, 1.0)); }
		CoverScale Interreflection(const SlabTables&, const SurfaceCover&, Vec3, Vec3) const override { return {}; }
		double Roughness(const SlabTables&, const SurfaceCover&) const override { return 0.3; }
		Vec3 MeanRoundTrip(const SlabTables&, const SurfaceCover& c) const override {
			const double t = std::clamp(c.payload[0], 0.0, 1.0);
			return Splat(t * t);
		}
		std::vector<SurfaceCover> ExampleCovers() const override {
			SurfaceCover c;
			c.kind = Id();
			c.coverage = 1.0;
			c.payload[0] = 0.6;
			return { c };
		}
	};
	inline const TestVeilCover kTestVeilCover;

	// TEST_VEIL: a Lambertian closure of its base's diffuse albedo (payload p0.rgb), with a 32-byte record whose word 4 is its
	// veil's T (a float), kept in the payload's p2.w; in a top it makes a TEST_VEIL cover.
	class TestVeilClosure final : public ClosureKindModel {
	public:
		ClosureKind Id() const override { return static_cast<ClosureKind>(31); }
		std::string_view Name() const override { return "TEST_VEIL"; }
		std::string_view HlslType() const override { return "SlabClosureTestVeil"; }
		std::string_view HlslInclude() const override { return "TestKinds/testVeil.hlsli"; }
		static Vec3 AlbedoOf(const SurfaceClosure& c) { return Clamp01(Vec3{ c.payload[0], c.payload[1], c.payload[2] }); }
		SurfaceResponse EvaluateLocal(const SlabTables&, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
			SurfaceResponse r;
			if (l.z > 0.0 && v.z > 0.0) r.diffuse = AlbedoOf(c) * kInvPi;
			return r;
		}
		SurfaceResponse Albedo(const SlabTables&, const SurfaceClosure& c, double muV) const override {
			SurfaceResponse r;
			if (muV > 0.0) r.diffuse = AlbedoOf(c);
			return r;
		}
		SurfaceResponse AverageAlbedo(const SlabTables&, const SurfaceClosure& c) const override { return { AlbedoOf(c), Vec3{} }; }
		bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override { return lobe == kDiffuseLobe && MaxComponent(AlbedoOf(c)) > 0.0; }
		Vec3 SampleLocal(const SlabTables&, const SurfaceClosure&, Vec3, double u0, double u1, uint32_t) const override { return SampleCosine(u0, u1); }
		double PdfLocal(const SlabTables&, const SurfaceClosure&, Vec3 l, Vec3, uint32_t) const override { return l.z > 0.0 ? l.z * kInvPi : 0.0; }
		ClosureShape Shape(const SlabTables&, const SurfaceClosure& c) const override {
			ClosureShape shape;
			shape.roughness = 1.0;
			shape.diffuseColor = AlbedoOf(c);
			return shape;
		}
		double GuideInverseEss(const SlabTables&, const SurfaceClosure&, double) const override { return 1.0; }
		uint32_t RecordWords() const override { return 8; }
		std::vector<KindRecordInput> RecordInputs() const override { return { { "veil", 1, false, { 0.5, 0, 0, 0 } } }; }
		KindWords EncodeRecord(std::span<const double> p) const override {
			KindWords w{};
			w[4] = std::bit_cast<uint32_t>(float(std::clamp(p.size() > 0 ? p[0] : 0.5, 0.0, 1.0)));
			return w;
		}
		SurfaceClosure FromBase(const SurfaceClosure& base, const KindWords& record) const override {
			SurfaceClosure c = base;
			c.kind = Id();
			c.payload = { base.payload[0], base.payload[1], base.payload[2], 0, 0, 0, 0, 0, 0, 0, 0, double(std::bit_cast<float>(record[4])) };
			return c;
		}
		SurfaceCover MakeCover(const CoverSource& source, double coverage, double weight, int parent) const override {
			SurfaceCover c;
			c.kind = kTestVeilCover.Id();
			c.payload[0] = source.closure.payload[11];
			c.normal = source.closure.normal;
			c.coverage = coverage;
			c.weight = weight;
			c.parent = parent;
			return c;
		}
		const CoverKindModel* CoverModel() const override { return &kTestVeilCover; }
		std::vector<SurfaceClosure> ExampleClosures() const override {
			SlabParameters p;
			p.diffuseAlbedo = { 0.6, 0.5, 0.4 };
			p.roughness = 0.4;
			return { FromBase(MakeSlabClosure(p), EncodeRecord(std::vector<double>{ 0.7 })) };
		}
	};

	inline const TestRippleExtension kTestRipple;
	inline const TestVeilClosure kTestVeil;

	// Registers both, once per process (registration must precede CloseKindRegistration).
	inline void RegisterTestKinds() {
		if (FindClosureKind(kTestVeil.Name()) == nullptr) RegisterClosureKind(kTestVeil);
		if (FindExtensionKind(kTestRipple.Name()) == nullptr) RegisterExtensionKind(kTestRipple);
	}

} // namespace test_kinds
